// SPDX-License-Identifier: GPL-2.0
/*
 * semaforo_driver.c - Driver de dispositivo de caractere virtual para controle
 * de um semáforo de trânsito (Projeto BCC5002 - Sistemas Operacionais).
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#define DEVICE_NAME "semaforo"
#define CLASS_NAME  "semaforo_class"

#define DEFAULT_GREEN_SEC  5U
#define DEFAULT_YELLOW_SEC 2U
#define DEFAULT_RED_SEC    5U
#define MIN_DURATION_SEC   1U
#define MAX_DURATION_SEC   3600U

#define CMD_BUF_SIZE  64
#define READ_BUF_SIZE 256

enum semaforo_state {
	SEMAFORO_VERDE = 0,
	SEMAFORO_AMARELO,
	SEMAFORO_VERMELHO,
};

struct semaforo_dev {
	dev_t dev_num;
	struct cdev cdev;
	struct class *class;
	struct device *device;
	struct mutex lock;

	enum semaforo_state state;
	bool running;

	unsigned int green_sec;
	unsigned int yellow_sec;
	unsigned int red_sec;

	unsigned long transitions;
	unsigned long total_opens;
	int active_opens;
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

static const char *semaforo_effective_state(const struct semaforo_dev *dev)
{
	if (!dev->running)
		return "PAUSADO";

	return semaforo_state_name(dev->state);
}

static void semaforo_reset_defaults(struct semaforo_dev *dev)
{
	dev->state = SEMAFORO_VERDE;
	dev->running = false;
	dev->green_sec = DEFAULT_GREEN_SEC;
	dev->yellow_sec = DEFAULT_YELLOW_SEC;
	dev->red_sec = DEFAULT_RED_SEC;
	dev->transitions = 0;
}

static int semaforo_apply_duration(const char *cmd, const char *prefix,
				   unsigned int *target, const char *label)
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

	*target = val;
	pr_info("duracao do sinal %s configurada para %u s\n", label, val);
	return 1;
}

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
	size_t i;
	int ret;

	if (strcmp(cmd, "start") == 0) {
		if (!semaforo.running) {
			semaforo.running = true;
			semaforo.transitions++;
			pr_info("ciclo iniciado (estado=%s)\n",
				semaforo_state_name(semaforo.state));
		}
		return 0;
	}

	if (strcmp(cmd, "pause") == 0) {
		if (semaforo.running) {
			semaforo.running = false;
			pr_info("ciclo pausado (ultimo estado=%s)\n",
				semaforo_state_name(semaforo.state));
		}
		return 0;
	}

	if (strcmp(cmd, "reset") == 0) {
		semaforo_reset_defaults(&semaforo);
		pr_info("semaforo reiniciado para configuracao padrao\n");
		return 0;
	}

	for (i = 0; i < ARRAY_SIZE(duration_cmds); i++) {
		ret = semaforo_apply_duration(cmd, duration_cmds[i].prefix,
					      duration_cmds[i].target,
					      duration_cmds[i].label);
		if (ret < 0)
			return ret;
		if (ret > 0)
			return 0;
	}

	return -EINVAL;
}

static int semaforo_open(struct inode *inode, struct file *filp)
{
	if (mutex_lock_interruptible(&semaforo.lock))
		return -ERESTARTSYS;

	semaforo.active_opens++;
	semaforo.total_opens++;
	pr_info("dispositivo aberto (ativas=%d, total=%lu)\n",
		semaforo.active_opens, semaforo.total_opens);

	mutex_unlock(&semaforo.lock);
	return 0;
}

static int semaforo_release(struct inode *inode, struct file *filp)
{
	mutex_lock(&semaforo.lock);

	if (semaforo.active_opens > 0)
		semaforo.active_opens--;

	pr_info("dispositivo fechado (ativas=%d)\n", semaforo.active_opens);

	mutex_unlock(&semaforo.lock);
	return 0;
}

static ssize_t semaforo_read(struct file *filp, char __user *buf,
			     size_t count, loff_t *ppos)
{
	char out[READ_BUF_SIZE];
	int len;
	size_t to_copy;

	if (!buf)
		return -EFAULT;

	if (mutex_lock_interruptible(&semaforo.lock))
		return -ERESTARTSYS;

	len = scnprintf(out, sizeof(out),
			"Estado: %s\n"
			"Sinal atual: %s\n"
			"Ciclo: %s\n"
			"Duracoes (s): verde=%u, amarelo=%u, vermelho=%u\n"
			"Transicoes: %lu\n"
			"Aberturas: total=%lu, ativas=%d\n",
			semaforo_effective_state(&semaforo),
			semaforo_state_name(semaforo.state),
			semaforo.running ? "ATIVO" : "PAUSADO",
			semaforo.green_sec,
			semaforo.yellow_sec,
			semaforo.red_sec,
			semaforo.transitions,
			semaforo.total_opens,
			semaforo.active_opens);

	mutex_unlock(&semaforo.lock);

	if (*ppos < 0 || *ppos >= len)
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
	char kbuf[CMD_BUF_SIZE];
	char *cmd;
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

	if (mutex_lock_interruptible(&semaforo.lock))
		return -ERESTARTSYS;

	ret = semaforo_apply_command(cmd);
	mutex_unlock(&semaforo.lock);

	if (ret < 0) {
		pr_warn("comando invalido recebido: '%s'\n", cmd);
		return ret;
	}

	return (ssize_t)count;
}

static const struct file_operations semaforo_fops = {
	.owner   = THIS_MODULE,
	.open    = semaforo_open,
	.release = semaforo_release,
	.read    = semaforo_read,
	.write   = semaforo_write,
};

static int __init semaforo_init(void)
{
	int ret;

	mutex_init(&semaforo.lock);
	semaforo_reset_defaults(&semaforo);
	semaforo.total_opens = 0;
	semaforo.active_opens = 0;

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

	pr_info("modulo carregado: /dev/%s (major=%d, minor=%d)\n",
		DEVICE_NAME, MAJOR(semaforo.dev_num), MINOR(semaforo.dev_num));
	return 0;

err_device:
	class_destroy(semaforo.class);
err_class:
	cdev_del(&semaforo.cdev);
err_cdev:
	unregister_chrdev_region(semaforo.dev_num, 1);
err_chrdev:
	mutex_destroy(&semaforo.lock);
	return ret;
}

static void __exit semaforo_exit(void)
{
	device_destroy(semaforo.class, semaforo.dev_num);
	class_destroy(semaforo.class);
	cdev_del(&semaforo.cdev);
	unregister_chrdev_region(semaforo.dev_num, 1);
	mutex_destroy(&semaforo.lock);

	pr_info("modulo descarregado com sucesso\n");
}

module_init(semaforo_init);
module_exit(semaforo_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Equipe BCC5002 - UTFPR");
MODULE_DESCRIPTION("Driver de caractere virtual para controlador de semaforo");
MODULE_VERSION("0.1");
