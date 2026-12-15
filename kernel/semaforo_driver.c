// SPDX-License-Identifier: GPL-2.0
/*
 * semaforo_driver.c - Driver de dispositivo de caractere virtual para controle
 * de um semáforo de trânsito (Projeto de BCC5002 - Sistemas Operacionais - UTFPR).
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/timer.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#include "semaforo_ioctl.h"

#define DEVICE_NAME "semaforo"
#define CLASS_NAME  "semaforo_class"
#define PROC_NAME   "semaforo"

#define DEFAULT_GREEN_SEC  5U
#define DEFAULT_YELLOW_SEC 2U
#define DEFAULT_RED_SEC    5U
#define MIN_DURATION_SEC   SEMAFORO_DURACAO_MIN
#define MAX_DURATION_SEC   SEMAFORO_DURACAO_MAX

#define CMD_BUF_SIZE  64
#define READ_BUF_SIZE 640

/* Estados possíveis do ciclo do semáforo. */
enum semaforo_state {
	SEMAFORO_VERDE = 0,
	SEMAFORO_AMARELO,
	SEMAFORO_VERMELHO,
};

/* Cópia consistente do estado e estatísticas para leitura sem lock prolongado. */
struct semaforo_snapshot {
	enum semaforo_state state;
	bool running;

	unsigned int green_sec;
	unsigned int yellow_sec;
	unsigned int red_sec;

	unsigned long transitions;
	unsigned long green_to_yellow;
	unsigned long yellow_to_red;
	unsigned long red_to_green;
	unsigned long completed_cycles;

	unsigned long total_opens;
	int active_opens;
	unsigned long dev_reads;
	unsigned long proc_reads;
	unsigned long dev_writes;
	unsigned long proc_writes;
	unsigned long ioctl_calls;
};

struct semaforo_dev {
	dev_t dev_num;
	struct cdev cdev;
	struct class *class;
	struct device *device;
	struct proc_dir_entry *proc_entry;

	/* cmd_mutex serializa comandos de escrita; state_lock protege estado e timer. */
	struct mutex cmd_mutex;
	spinlock_t state_lock;
	struct timer_list timer;

	enum semaforo_state state;
	bool running;
	bool exiting;

	unsigned int green_sec;
	unsigned int yellow_sec;
	unsigned int red_sec;

	unsigned long transitions;
	unsigned long green_to_yellow;
	unsigned long yellow_to_red;
	unsigned long red_to_green;
	unsigned long completed_cycles;

	unsigned long total_opens;
	int active_opens;
	unsigned long dev_reads;
	unsigned long proc_reads;
	unsigned long dev_writes;
	unsigned long proc_writes;
	unsigned long ioctl_calls;
};

static struct semaforo_dev semaforo;

static const char *semaforo_state_name(enum semaforo_state state)
{
	switch (state) {
	case SEMAFORO_VERDE:
		return "VERDE";
	case SEMAFORO_AMARELO:
		return "AMARELO";
	case SEMAFORO_VERMELHO:
		return "VERMELHO";
	default:
		return "DESCONHECIDO";
	}
}

static const char *semaforo_effective_state(bool running,
					    enum semaforo_state state)
{
	if (!running)
		return "PAUSADO";

	return semaforo_state_name(state);
}

static unsigned int semaforo_state_duration_sec(const struct semaforo_dev *dev,
						enum semaforo_state state)
{
	switch (state) {
	case SEMAFORO_VERDE:
		return dev->green_sec;
	case SEMAFORO_AMARELO:
		return dev->yellow_sec;
	case SEMAFORO_VERMELHO:
		return dev->red_sec;
	default:
		return DEFAULT_GREEN_SEC;
	}
}

/*
 * Agenda o próximo disparo do timer para a duração do sinal atual.
 * Deve ser chamada com dev->state_lock retido.
 */
static void semaforo_arm_timer_locked(struct semaforo_dev *dev)
{
	unsigned int sec = semaforo_state_duration_sec(dev, dev->state);
	unsigned long delay = msecs_to_jiffies(sec * 1000U);

	if (delay == 0)
		delay = 1;

	mod_timer(&dev->timer, jiffies + delay);
}

/*
 * Cancela (ou encerra permanentemente, se shutdown=true) o timer de forma síncrona.
 * Deve ser chamada sem dev->state_lock retido para evitar deadlock com o callback.
 */
static void semaforo_stop_timer_sync(struct timer_list *timer, bool shutdown)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 2, 0)
	if (shutdown)
		timer_shutdown_sync(timer);
	else
		timer_delete_sync(timer);
#else
	(void)shutdown;
	del_timer_sync(timer);
#endif
}

static void semaforo_reset_defaults_locked(struct semaforo_dev *dev)
{
	dev->state = SEMAFORO_VERDE;
	dev->running = false;
	dev->green_sec = DEFAULT_GREEN_SEC;
	dev->yellow_sec = DEFAULT_YELLOW_SEC;
	dev->red_sec = DEFAULT_RED_SEC;
	dev->transitions = 0;
	dev->green_to_yellow = 0;
	dev->yellow_to_red = 0;
	dev->red_to_green = 0;
	dev->completed_cycles = 0;
}

/* Callback do timer (contexto atômico/softirq): avança VERDE -> AMARELO -> VERMELHO -> VERDE. */
static void semaforo_timer_cb(struct timer_list *t)
{
	struct semaforo_dev *dev = container_of(t, struct semaforo_dev, timer);
	unsigned long flags;
	enum semaforo_state prev_state;
	enum semaforo_state next_state;

	spin_lock_irqsave(&dev->state_lock, flags);

	if (!dev->running || dev->exiting) {
		spin_unlock_irqrestore(&dev->state_lock, flags);
		return;
	}

	prev_state = dev->state;
	switch (prev_state) {
	case SEMAFORO_VERDE:
		next_state = SEMAFORO_AMARELO;
		dev->green_to_yellow++;
		break;
	case SEMAFORO_AMARELO:
		next_state = SEMAFORO_VERMELHO;
		dev->yellow_to_red++;
		break;
	case SEMAFORO_VERMELHO:
	default:
		next_state = SEMAFORO_VERDE;
		dev->red_to_green++;
		dev->completed_cycles++;
		break;
	}

	dev->state = next_state;
	dev->transitions++;
	semaforo_arm_timer_locked(dev);

	spin_unlock_irqrestore(&dev->state_lock, flags);

	pr_info("transicao automatica: %s -> %s\n",
		semaforo_state_name(prev_state),
		semaforo_state_name(next_state));
}

/*
 * Interpreta comandos "prefix<valor>" e valida o intervalo [MIN, MAX].
 * Retorna 1 se correspondeu ao prefixo, 0 caso contrário ou -EINVAL se inválido.
 */
static int semaforo_parse_duration(const char *cmd, const char *prefix,
				   unsigned int *out_val)
{
	size_t prefix_len = strlen(prefix);
	unsigned int val;
	int ret;

	if (strncmp(cmd, prefix, prefix_len) != 0)
		return 0;

	if (cmd[prefix_len] == '\0')
		return -EINVAL;

	ret = kstrtouint(cmd + prefix_len, 10, &val);
	if (ret < 0)
		return -EINVAL;

	if (val < MIN_DURATION_SEC || val > MAX_DURATION_SEC)
		return -EINVAL;

	*out_val = val;
	return 1;
}

/*
 * Funções de controle do ciclo. Todas devem ser chamadas com
 * semaforo.cmd_mutex retido (serializa comandos vindos de write e ioctl).
 */

/* Inicia/retoma o ciclo a partir do sinal atual. */
static void semaforo_cmd_start(void)
{
	unsigned long flags;
	bool started = false;
	enum semaforo_state cur_state;

	spin_lock_irqsave(&semaforo.state_lock, flags);
	cur_state = semaforo.state;
	if (!semaforo.running && !semaforo.exiting) {
		semaforo.running = true;
		semaforo_arm_timer_locked(&semaforo);
		started = true;
	}
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	if (started)
		pr_info("ciclo iniciado (estado=%s)\n",
			semaforo_state_name(cur_state));
}

/* Pausa o ciclo, mantendo o sinal atual. */
static void semaforo_cmd_pause(void)
{
	unsigned long flags;
	bool was_running;
	enum semaforo_state last_state;

	spin_lock_irqsave(&semaforo.state_lock, flags);
	was_running = semaforo.running;
	semaforo.running = false;
	last_state = semaforo.state;
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	if (was_running) {
		/* Nunca chamar timer_delete_sync com state_lock retido. */
		semaforo_stop_timer_sync(&semaforo.timer, false);
		pr_info("ciclo pausado (ultimo estado=%s)\n",
			semaforo_state_name(last_state));
	}
}

/* Volta ao VERDE e (re)inicia o ciclo, preservando durações e estatísticas. */
static void semaforo_cmd_restart(void)
{
	unsigned long flags;

	spin_lock_irqsave(&semaforo.state_lock, flags);
	semaforo.running = false;
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	semaforo_stop_timer_sync(&semaforo.timer, false);

	spin_lock_irqsave(&semaforo.state_lock, flags);
	if (!semaforo.exiting) {
		semaforo.state = SEMAFORO_VERDE;
		semaforo.running = true;
		semaforo_arm_timer_locked(&semaforo);
	}
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	pr_info("ciclo reiniciado a partir do VERDE\n");
}

/* Para o ciclo e restaura durações padrão e contadores de transição. */
static void semaforo_cmd_reset(void)
{
	unsigned long flags;

	spin_lock_irqsave(&semaforo.state_lock, flags);
	semaforo.running = false;
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	semaforo_stop_timer_sync(&semaforo.timer, false);

	spin_lock_irqsave(&semaforo.state_lock, flags);
	semaforo_reset_defaults_locked(&semaforo);
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	pr_info("semaforo reiniciado para configuracao padrao\n");
}

/*
 * Executa comandos textuais de controle e configuração sobre o semáforo.
 * Deve ser chamada com semaforo.cmd_mutex retido.
 */
static int semaforo_apply_command(const char *cmd)
{
	struct {
		const char *prefix;
		unsigned int *target;
		const char *label;
	} const duration_cmds[] = {
		{ "green=",  &semaforo.green_sec,  "verde" },
		{ "yellow=", &semaforo.yellow_sec, "amarelo" },
		{ "red=",    &semaforo.red_sec,    "vermelho" },
	};
	unsigned long flags;
	size_t i;

	if (strcmp(cmd, "start") == 0) {
		semaforo_cmd_start();
		return 0;
	}

	if (strcmp(cmd, "pause") == 0) {
		semaforo_cmd_pause();
		return 0;
	}

	if (strcmp(cmd, "restart") == 0) {
		semaforo_cmd_restart();
		return 0;
	}

	if (strcmp(cmd, "reset") == 0) {
		semaforo_cmd_reset();
		return 0;
	}

	for (i = 0; i < ARRAY_SIZE(duration_cmds); i++) {
		unsigned int val = 0;
		int ret = semaforo_parse_duration(cmd, duration_cmds[i].prefix,
						  &val);
		if (ret < 0)
			return ret;
		if (ret > 0) {
			spin_lock_irqsave(&semaforo.state_lock, flags);
			*duration_cmds[i].target = val;
			spin_unlock_irqrestore(&semaforo.state_lock, flags);

			pr_info("duracao do sinal %s configurada para %u s\n",
				duration_cmds[i].label, val);
			return 0;
		}
	}

	return -EINVAL;
}

/* Captura snapshot atômico do dispositivo e contabiliza leituras quando indicado. */
static void semaforo_take_snapshot(struct semaforo_snapshot *snap,
				   bool count_dev_read,
				   bool count_proc_read)
{
	unsigned long flags;

	spin_lock_irqsave(&semaforo.state_lock, flags);

	if (count_dev_read)
		semaforo.dev_reads++;
	if (count_proc_read)
		semaforo.proc_reads++;

	snap->state = semaforo.state;
	snap->running = semaforo.running;
	snap->green_sec = semaforo.green_sec;
	snap->yellow_sec = semaforo.yellow_sec;
	snap->red_sec = semaforo.red_sec;
	snap->transitions = semaforo.transitions;
	snap->green_to_yellow = semaforo.green_to_yellow;
	snap->yellow_to_red = semaforo.yellow_to_red;
	snap->red_to_green = semaforo.red_to_green;
	snap->completed_cycles = semaforo.completed_cycles;
	snap->total_opens = semaforo.total_opens;
	snap->active_opens = semaforo.active_opens;
	snap->dev_reads = semaforo.dev_reads;
	snap->proc_reads = semaforo.proc_reads;
	snap->dev_writes = semaforo.dev_writes;
	snap->proc_writes = semaforo.proc_writes;
	snap->ioctl_calls = semaforo.ioctl_calls;

	spin_unlock_irqrestore(&semaforo.state_lock, flags);
}

/* Formata o relatório textual compartilhado entre /dev/semaforo e /proc/semaforo. */
static int semaforo_format_status(char *buf, size_t size,
				  const struct semaforo_snapshot *snap)
{
	unsigned long total_reads = snap->dev_reads + snap->proc_reads;
	unsigned long total_writes = snap->dev_writes + snap->proc_writes;

	return scnprintf(buf, size,
			 "Estado: %s\n"
			 "Sinal atual: %s\n"
			 "Ciclo: %s\n"
			 "Duracoes (s): verde=%u, amarelo=%u, vermelho=%u\n"
			 "Transicoes: %lu (verde->amarelo=%lu, amarelo->vermelho=%lu, vermelho->verde=%lu)\n"
			 "Ciclos completos: %lu\n"
			 "Aberturas (/dev): total=%lu, ativas=%d\n"
			 "Leituras: total=%lu (dev=%lu, proc=%lu)\n"
			 "Escritas: total=%lu (dev=%lu, proc=%lu)\n"
			 "Chamadas ioctl: %lu\n",
			 semaforo_effective_state(snap->running, snap->state),
			 semaforo_state_name(snap->state),
			 snap->running ? "ATIVO" : "PAUSADO",
			 snap->green_sec,
			 snap->yellow_sec,
			 snap->red_sec,
			 snap->transitions,
			 snap->green_to_yellow,
			 snap->yellow_to_red,
			 snap->red_to_green,
			 snap->completed_cycles,
			 snap->total_opens,
			 snap->active_opens,
			 total_reads,
			 snap->dev_reads,
			 snap->proc_reads,
			 total_writes,
			 snap->dev_writes,
			 snap->proc_writes,
			 snap->ioctl_calls);
}

/* Fluxo comum de escrita para /dev/semaforo e /proc/semaforo. */
static ssize_t semaforo_handle_write(const char __user *buf, size_t count,
				     bool is_proc)
{
	char kbuf[CMD_BUF_SIZE];
	char *cmd;
	unsigned long flags;
	int ret;

	if (!buf)
		return -EFAULT;

	if (count == 0 || count >= CMD_BUF_SIZE)
		return -EINVAL;

	if (copy_from_user(kbuf, buf, count))
		return -EFAULT;

	kbuf[count] = '\0';
	cmd = strim(kbuf);
	if (*cmd == '\0')
		return -EINVAL;

	if (mutex_lock_interruptible(&semaforo.cmd_mutex))
		return -ERESTARTSYS;

	spin_lock_irqsave(&semaforo.state_lock, flags);
	if (is_proc)
		semaforo.proc_writes++;
	else
		semaforo.dev_writes++;
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	ret = semaforo_apply_command(cmd);
	mutex_unlock(&semaforo.cmd_mutex);

	if (ret < 0) {
		pr_warn("comando invalido recebido (%s): '%s'\n",
			is_proc ? "/proc" : "/dev", cmd);
		return ret;
	}

	return (ssize_t)count;
}

/* Contabiliza aberturas ativas/totais em /dev/semaforo. */
static int semaforo_open(struct inode *inode, struct file *filp)
{
	unsigned long flags;
	unsigned long total;
	int active;

	spin_lock_irqsave(&semaforo.state_lock, flags);
	semaforo.active_opens++;
	semaforo.total_opens++;
	active = semaforo.active_opens;
	total = semaforo.total_opens;
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	pr_info("dispositivo aberto (ativas=%d, total=%lu)\n", active, total);
	return 0;
}

static int semaforo_release(struct inode *inode, struct file *filp)
{
	unsigned long flags;
	int active;

	spin_lock_irqsave(&semaforo.state_lock, flags);
	if (semaforo.active_opens > 0)
		semaforo.active_opens--;
	active = semaforo.active_opens;
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	pr_info("dispositivo fechado (ativas=%d)\n", active);
	return 0;
}

/* Lê o snapshot formatado respeitando o deslocamento (*ppos). */
static ssize_t semaforo_read(struct file *filp, char __user *buf,
			     size_t count, loff_t *ppos)
{
	struct semaforo_snapshot snap;
	char out[READ_BUF_SIZE];
	int len;
	size_t to_copy;

	if (!buf)
		return -EFAULT;

	if (*ppos < 0 || count == 0)
		return 0;

	semaforo_take_snapshot(&snap, *ppos == 0, false);
	len = semaforo_format_status(out, sizeof(out), &snap);

	if (*ppos >= len)
		return 0;

	to_copy = min(count, (size_t)(len - *ppos));
	if (copy_to_user(buf, out + *ppos, to_copy))
		return -EFAULT;

	*ppos += to_copy;
	return (ssize_t)to_copy;
}

static ssize_t semaforo_write(struct file *filp, const char __user *buf,
			      size_t count, loff_t *ppos)
{
	return semaforo_handle_write(buf, count, false);
}

static bool semaforo_duration_valid(__u32 sec)
{
	return sec >= MIN_DURATION_SEC && sec <= MAX_DURATION_SEC;
}

/* SEMAFORO_IOC_SET_DURACOES: valida as 3 durações antes de aplicar qualquer uma. */
static long semaforo_ioctl_set_duracoes(void __user *uarg)
{
	struct semaforo_duracoes d;
	unsigned long flags;

	if (copy_from_user(&d, uarg, sizeof(d)))
		return -EFAULT;

	if (d.reservado != 0 ||
	    !semaforo_duration_valid(d.verde) ||
	    !semaforo_duration_valid(d.amarelo) ||
	    !semaforo_duration_valid(d.vermelho)) {
		pr_warn("ioctl SET_DURACOES rejeitado: verde=%u amarelo=%u vermelho=%u (limites %u..%u)\n",
			d.verde, d.amarelo, d.vermelho,
			MIN_DURATION_SEC, MAX_DURATION_SEC);
		return -EINVAL;
	}

	if (mutex_lock_interruptible(&semaforo.cmd_mutex))
		return -ERESTARTSYS;

	/* Aplicação atômica: nenhum leitor observa uma combinação parcial. */
	spin_lock_irqsave(&semaforo.state_lock, flags);
	semaforo.green_sec = d.verde;
	semaforo.yellow_sec = d.amarelo;
	semaforo.red_sec = d.vermelho;
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	mutex_unlock(&semaforo.cmd_mutex);

	pr_info("ioctl: duracoes configuradas (verde=%u, amarelo=%u, vermelho=%u)\n",
		d.verde, d.amarelo, d.vermelho);
	return 0;
}

/* SEMAFORO_IOC_CONTROLE: INICIAR, PAUSAR ou REINICIAR o ciclo. */
static long semaforo_ioctl_controle(void __user *uarg)
{
	__u32 acao;

	if (get_user(acao, (__u32 __user *)uarg))
		return -EFAULT;

	if (acao != SEMAFORO_ACAO_INICIAR &&
	    acao != SEMAFORO_ACAO_PAUSAR &&
	    acao != SEMAFORO_ACAO_REINICIAR) {
		pr_warn("ioctl CONTROLE rejeitado: acao invalida (%u)\n", acao);
		return -EINVAL;
	}

	if (mutex_lock_interruptible(&semaforo.cmd_mutex))
		return -ERESTARTSYS;

	switch (acao) {
	case SEMAFORO_ACAO_INICIAR:
		semaforo_cmd_start();
		break;
	case SEMAFORO_ACAO_PAUSAR:
		semaforo_cmd_pause();
		break;
	case SEMAFORO_ACAO_REINICIAR:
		semaforo_cmd_restart();
		break;
	}

	mutex_unlock(&semaforo.cmd_mutex);
	return 0;
}

/* SEMAFORO_IOC_GET_DURACOES: copia as durações atuais para o usuário. */
static long semaforo_ioctl_get_duracoes(void __user *uarg)
{
	struct semaforo_snapshot snap;
	struct semaforo_duracoes d;

	semaforo_take_snapshot(&snap, false, false);

	memset(&d, 0, sizeof(d));
	d.verde = snap.green_sec;
	d.amarelo = snap.yellow_sec;
	d.vermelho = snap.red_sec;

	if (copy_to_user(uarg, &d, sizeof(d)))
		return -EFAULT;
	return 0;
}

/* SEMAFORO_IOC_GET_STATUS: copia estado atual e estatísticas para o usuário. */
static long semaforo_ioctl_get_status(void __user *uarg)
{
	struct semaforo_snapshot snap;
	struct semaforo_status st;

	semaforo_take_snapshot(&snap, false, false);

	/* memset evita vazar bytes de pilha do kernel para o espaço de usuário. */
	memset(&st, 0, sizeof(st));
	st.estado = (__u32)snap.state;
	st.executando = snap.running ? 1 : 0;
	st.duracoes.verde = snap.green_sec;
	st.duracoes.amarelo = snap.yellow_sec;
	st.duracoes.vermelho = snap.red_sec;
	st.transicoes = snap.transitions;
	st.verde_para_amarelo = snap.green_to_yellow;
	st.amarelo_para_vermelho = snap.yellow_to_red;
	st.vermelho_para_verde = snap.red_to_green;
	st.ciclos_completos = snap.completed_cycles;
	st.aberturas_total = snap.total_opens;
	st.aberturas_ativas = snap.active_opens > 0 ? snap.active_opens : 0;
	st.leituras_dev = snap.dev_reads;
	st.leituras_proc = snap.proc_reads;
	st.escritas_dev = snap.dev_writes;
	st.escritas_proc = snap.proc_writes;
	st.chamadas_ioctl = snap.ioctl_calls;

	if (copy_to_user(uarg, &st, sizeof(st)))
		return -EFAULT;
	return 0;
}

/* SEMAFORO_IOC_ZERAR_STATS: zera contadores de uso e de transições. */
static long semaforo_ioctl_zerar_stats(void)
{
	unsigned long flags;

	if (mutex_lock_interruptible(&semaforo.cmd_mutex))
		return -ERESTARTSYS;

	spin_lock_irqsave(&semaforo.state_lock, flags);
	semaforo.transitions = 0;
	semaforo.green_to_yellow = 0;
	semaforo.yellow_to_red = 0;
	semaforo.red_to_green = 0;
	semaforo.completed_cycles = 0;
	semaforo.total_opens = 0;
	semaforo.dev_reads = 0;
	semaforo.proc_reads = 0;
	semaforo.dev_writes = 0;
	semaforo.proc_writes = 0;
	semaforo.ioctl_calls = 0;
	/* active_opens não é zerado: reflete descritores realmente abertos. */
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	mutex_unlock(&semaforo.cmd_mutex);

	pr_info("ioctl: estatisticas zeradas\n");
	return 0;
}

/* Ponto de entrada de ioctl: valida magic/número e contabiliza chamadas válidas. */
static long semaforo_ioctl(struct file *filp, unsigned int cmd,
			   unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	unsigned long flags;

	/* Rejeita comandos que não pertencem a este driver. */
	if (_IOC_TYPE(cmd) != SEMAFORO_IOC_MAGIC ||
	    _IOC_NR(cmd) == 0 || _IOC_NR(cmd) > SEMAFORO_IOC_MAXNR)
		return -ENOTTY;

	spin_lock_irqsave(&semaforo.state_lock, flags);
	semaforo.ioctl_calls++;
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	switch (cmd) {
	case SEMAFORO_IOC_SET_DURACOES:
		return semaforo_ioctl_set_duracoes(uarg);
	case SEMAFORO_IOC_GET_DURACOES:
		return semaforo_ioctl_get_duracoes(uarg);
	case SEMAFORO_IOC_CONTROLE:
		return semaforo_ioctl_controle(uarg);
	case SEMAFORO_IOC_GET_STATUS:
		return semaforo_ioctl_get_status(uarg);
	case SEMAFORO_IOC_ZERAR_STATS:
		return semaforo_ioctl_zerar_stats();
	default:
		/* Número válido, mas direção/tamanho não conferem com o header. */
		return -ENOTTY;
	}
}

static const struct file_operations semaforo_fops = {
	.owner          = THIS_MODULE,
	.open           = semaforo_open,
	.release        = semaforo_release,
	.read           = semaforo_read,
	.write          = semaforo_write,
	.unlocked_ioctl = semaforo_ioctl,
	.compat_ioctl   = compat_ptr_ioctl,
};

/* Callback seq_file para leitura formatada de /proc/semaforo. */
static int semaforo_proc_show(struct seq_file *m, void *v)
{
	struct semaforo_snapshot snap;
	char out[READ_BUF_SIZE];

	semaforo_take_snapshot(&snap, false, true);
	semaforo_format_status(out, sizeof(out), &snap);
	seq_puts(m, out);
	return 0;
}

static int semaforo_proc_open(struct inode *inode, struct file *filp)
{
	return single_open(filp, semaforo_proc_show, NULL);
}

static ssize_t semaforo_proc_write(struct file *filp, const char __user *buf,
				   size_t count, loff_t *ppos)
{
	return semaforo_handle_write(buf, count, true);
}

static const struct proc_ops semaforo_proc_ops = {
	.proc_open    = semaforo_proc_open,
	.proc_read    = seq_read,
	.proc_write   = semaforo_proc_write,
	.proc_lseek   = seq_lseek,
	.proc_release = single_release,
};

/* Inicializa primitivas de sincronização, timer, /dev/semaforo e /proc/semaforo. */
static int __init semaforo_init(void)
{
	int ret;

	mutex_init(&semaforo.cmd_mutex);
	spin_lock_init(&semaforo.state_lock);
	timer_setup(&semaforo.timer, semaforo_timer_cb, 0);

	semaforo_reset_defaults_locked(&semaforo);
	semaforo.exiting = false;
	semaforo.total_opens = 0;
	semaforo.active_opens = 0;
	semaforo.dev_reads = 0;
	semaforo.proc_reads = 0;
	semaforo.dev_writes = 0;
	semaforo.proc_writes = 0;
	semaforo.ioctl_calls = 0;

	ret = alloc_chrdev_region(&semaforo.dev_num, 0, 1, DEVICE_NAME);
	if (ret < 0) {
		pr_err("falha ao alocar numero major/minor (erro=%d)\n", ret);
		goto err_chrdev;
	}

	cdev_init(&semaforo.cdev, &semaforo_fops);
	semaforo.cdev.owner = THIS_MODULE;

	ret = cdev_add(&semaforo.cdev, semaforo.dev_num, 1);
	if (ret < 0) {
		pr_err("falha ao registrar cdev (erro=%d)\n", ret);
		goto err_cdev;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	semaforo.class = class_create(CLASS_NAME);
#else
	semaforo.class = class_create(THIS_MODULE, CLASS_NAME);
#endif
	if (IS_ERR(semaforo.class)) {
		ret = PTR_ERR(semaforo.class);
		pr_err("falha ao criar classe do dispositivo (erro=%d)\n", ret);
		goto err_class;
	}

	semaforo.device = device_create(semaforo.class, NULL, semaforo.dev_num,
					NULL, DEVICE_NAME);
	if (IS_ERR(semaforo.device)) {
		ret = PTR_ERR(semaforo.device);
		pr_err("falha ao criar /dev/%s (erro=%d)\n", DEVICE_NAME, ret);
		goto err_device;
	}

	semaforo.proc_entry = proc_create(PROC_NAME, 0666, NULL,
					  &semaforo_proc_ops);
	if (!semaforo.proc_entry) {
		ret = -ENOMEM;
		pr_err("falha ao criar /proc/%s\n", PROC_NAME);
		goto err_proc;
	}

	pr_info("modulo carregado: /dev/%s (major=%d, minor=%d) e /proc/%s\n",
		DEVICE_NAME, MAJOR(semaforo.dev_num), MINOR(semaforo.dev_num),
		PROC_NAME);
	return 0;

err_proc:
	device_destroy(semaforo.class, semaforo.dev_num);
err_device:
	class_destroy(semaforo.class);
err_class:
	cdev_del(&semaforo.cdev);
err_cdev:
	unregister_chrdev_region(semaforo.dev_num, 1);
err_chrdev:
	semaforo_stop_timer_sync(&semaforo.timer, true);
	mutex_destroy(&semaforo.cmd_mutex);
	return ret;
}

static void __exit semaforo_exit(void)
{
	unsigned long flags;

	/* Remove as interfaces antes de encerrar o timer para drenar acessos ativos. */
	proc_remove(semaforo.proc_entry);
	device_destroy(semaforo.class, semaforo.dev_num);
	class_destroy(semaforo.class);
	cdev_del(&semaforo.cdev);
	unregister_chrdev_region(semaforo.dev_num, 1);

	spin_lock_irqsave(&semaforo.state_lock, flags);
	semaforo.exiting = true;
	semaforo.running = false;
	spin_unlock_irqrestore(&semaforo.state_lock, flags);

	semaforo_stop_timer_sync(&semaforo.timer, true);
	mutex_destroy(&semaforo.cmd_mutex);

	pr_info("modulo descarregado com sucesso\n");
}

module_init(semaforo_init);
module_exit(semaforo_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Pseudo-sabichões");
MODULE_DESCRIPTION("Driver de caractere virtual para controlador de semaforo");
MODULE_VERSION("0.3");
