// SPDX-License-Identifier: GPL-2.0
/*
 * teste_concorrencia.c - Teste de estresse/concorrência do driver semaforo.
 *
 * Inicia o ciclo do semáforo e cria P processos com T threads cada. Durante
 * S segundos, cada thread repete:
 *   1. ioctl(SET_DURACOES) com verde == amarelo == vermelho == k (1..3 s)
 *   2. ioctl(GET_DURACOES)  -> as 3 durações devem ser iguais (atomicidade)
 *   3. ioctl(GET_STATUS)    -> invariantes das estatísticas
 *   4. write("start")       em /dev/semaforo
 *   5. write("start")       em /proc/semaforo
 *   6. open/read/close      de /dev/semaforo
 *   7. open/read/close      de /proc/semaforo
 *
 * Como as durações ficam entre 1 e 3 s e o teste dura S >= 4 s, o callback
 * do timer do kernel troca de sinal durante o teste, concorrendo com as
 * chamadas acima. O número de iterações de cada thread é somado em memória
 * compartilhada entre os processos; ao final o teste confere se nenhum
 * incremento de contador do driver foi perdido (esperado == obtido) e se
 * houve trocas de sinal. Deve ser executado sem outros usuários do
 * dispositivo, pois os contadores são globais.
 *
 * Uso: teste_concorrencia [processos] [threads] [segundos]
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "semaforo_ioctl.h"

#define DEV_PATH  "/dev/semaforo"
#define PROC_PATH "/proc/semaforo"
#define MIN_SEGUNDOS 4 /* > maior duração usada (3 s): garante trocas de sinal */

static unsigned int n_proc = 4, n_threads = 8, n_segundos = 6;
static struct timespec prazo; /* definido antes do fork, herdado pelos filhos */

/* Memória compartilhada entre todos os processos (mmap MAP_SHARED). */
struct compartilhado {
	unsigned long long iteracoes;  /* iterações completas, somadas por todas as threads */
	unsigned long long aberturas;  /* aberturas de /dev feitas pelas threads */
};
static struct compartilhado *shm;

struct resultado {
	unsigned long erros_syscall;
	unsigned long violacoes;
};

static void falha(struct resultado *r, const char *onde)
{
	r->erros_syscall++;
	if (r->erros_syscall <= 5)
		fprintf(stderr, "[pid %d] %s: %s\n", getpid(), onde, strerror(errno));
}

static void violacao(struct resultado *r, const char *msg)
{
	r->violacoes++;
	if (r->violacoes <= 5)
		fprintf(stderr, "[pid %d] VIOLACAO: %s\n", getpid(), msg);
}

static int prazo_esgotado(void)
{
	struct timespec agora;

	clock_gettime(CLOCK_MONOTONIC, &agora);
	return agora.tv_sec > prazo.tv_sec ||
	       (agora.tv_sec == prazo.tv_sec && agora.tv_nsec >= prazo.tv_nsec);
}

/* Lê um arquivo inteiro com um descritor novo (força leitura a partir do offset 0). */
static int ler_arquivo(const char *caminho)
{
	char buf[2048];
	ssize_t n;
	int fd = open(caminho, O_RDONLY);

	if (fd < 0)
		return -1;
	while ((n = read(fd, buf, sizeof(buf))) > 0)
		;
	close(fd);
	return n < 0 ? -1 : 0;
}

static int escrever_arquivo(int fd, const char *cmd)
{
	return write(fd, cmd, strlen(cmd)) == (ssize_t)strlen(cmd) ? 0 : -1;
}

static void *thread_trabalho(void *arg)
{
	struct resultado *r = arg;
	unsigned long long i, aberturas = 0;
	int fd = open(DEV_PATH, O_RDWR);
	int fd_proc = open(PROC_PATH, O_WRONLY);

	if (fd >= 0)
		aberturas++;
	if (fd < 0 || fd_proc < 0) {
		falha(r, "open");
		goto out;
	}

	for (i = 0; !prazo_esgotado(); i++) {
		uint32_t k = 1 + (uint32_t)((getpid() + i) % 3);
		struct semaforo_duracoes d = { k, k, k, 0 };
		struct semaforo_status st;

		if (ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d) < 0)
			falha(r, "SET_DURACOES");

		if (ioctl(fd, SEMAFORO_IOC_GET_DURACOES, &d) < 0)
			falha(r, "GET_DURACOES");
		else if (d.verde != d.amarelo || d.amarelo != d.vermelho)
			violacao(r, "duracoes parcialmente atualizadas");

		if (ioctl(fd, SEMAFORO_IOC_GET_STATUS, &st) < 0) {
			falha(r, "GET_STATUS");
		} else {
			if (st.estado > SEMAFORO_ESTADO_VERMELHO)
				violacao(r, "estado invalido");
			if (st.transicoes != st.verde_para_amarelo +
			    st.amarelo_para_vermelho + st.vermelho_para_verde)
				violacao(r, "transicoes != soma das transicoes por tipo");
			if (st.ciclos_completos != st.vermelho_para_verde)
				violacao(r, "ciclos_completos != vermelho_para_verde");
			if (st.duracoes.verde < SEMAFORO_DURACAO_MIN ||
			    st.duracoes.verde > SEMAFORO_DURACAO_MAX)
				violacao(r, "duracao fora do intervalo");
		}

		if (escrever_arquivo(fd, "start") < 0)
			falha(r, "write /dev");
		if (escrever_arquivo(fd_proc, "start") < 0)
			falha(r, "write /proc");
		if (ler_arquivo(DEV_PATH) < 0)
			falha(r, "read /dev");
		else
			aberturas++;
		if (ler_arquivo(PROC_PATH) < 0)
			falha(r, "read /proc");
	}

	__atomic_fetch_add(&shm->iteracoes, i, __ATOMIC_RELAXED);
out:
	__atomic_fetch_add(&shm->aberturas, aberturas, __ATOMIC_RELAXED);
	if (fd >= 0)
		close(fd);
	if (fd_proc >= 0)
		close(fd_proc);
	return NULL;
}

/* Executado em cada processo filho: dispara as threads e agrega os resultados. */
static int processo_filho(void)
{
	pthread_t *th = calloc(n_threads, sizeof(*th));
	struct resultado *res = calloc(n_threads, sizeof(*res));
	unsigned long erros = 0, violacoes = 0;
	unsigned int i, criadas;

	if (!th || !res)
		return 2;

	for (criadas = 0; criadas < n_threads; criadas++)
		if (pthread_create(&th[criadas], NULL, thread_trabalho, &res[criadas]) != 0)
			break;
	for (i = 0; i < criadas; i++) {
		pthread_join(th[i], NULL);
		erros += res[i].erros_syscall;
		violacoes += res[i].violacoes;
	}

	free(th);
	free(res);
	if (criadas < n_threads) {
		fprintf(stderr, "[pid %d] pthread_create falhou\n", getpid());
		return 2;
	}
	if (erros || violacoes) {
		fprintf(stderr, "[pid %d] erros=%lu violacoes=%lu\n",
			getpid(), erros, violacoes);
		return 1;
	}
	return 0;
}

static int conferir(const char *nome, unsigned long long esperado,
		    unsigned long long obtido)
{
	int ok = esperado == obtido;

	printf("  [%s] %-22s esperado=%-10llu obtido=%llu\n",
	       ok ? " OK " : "FAIL", nome, esperado, obtido);
	return ok ? 0 : 1;
}

static int conferir_minimo(const char *nome, unsigned long long minimo,
			   unsigned long long obtido)
{
	int ok = obtido >= minimo;

	printf("  [%s] %-22s minimo=%-12llu obtido=%llu\n",
	       ok ? " OK " : "FAIL", nome, minimo, obtido);
	return ok ? 0 : 1;
}

static int ler_arg(const char *s, unsigned int *out, unsigned int min,
		   unsigned int max)
{
	char *fim;
	unsigned long v = strtoul(s, &fim, 10);

	if (*s == '\0' || *fim != '\0' || v < min || v > max)
		return -1;
	*out = (unsigned int)v;
	return 0;
}

int main(int argc, char *argv[])
{
	struct semaforo_status antes, st;
	struct semaforo_duracoes orig;
	struct semaforo_duracoes um_segundo = { 1, 1, 1, 0 };
	unsigned long long ops;
	unsigned int i;
	uint32_t acao;
	int fd, falhas = 0, filhos_ok = 1;

	if ((argc > 1 && ler_arg(argv[1], &n_proc, 1, 256)) ||
	    (argc > 2 && ler_arg(argv[2], &n_threads, 1, 256)) ||
	    (argc > 3 && ler_arg(argv[3], &n_segundos, MIN_SEGUNDOS, 3600)) ||
	    argc > 4) {
		fprintf(stderr, "Uso: %s [processos 1..256] [threads 1..256] [segundos %d..3600]\n",
			argv[0], MIN_SEGUNDOS);
		return 2;
	}

	shm = mmap(NULL, sizeof(*shm), PROT_READ | PROT_WRITE,
		   MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (shm == MAP_FAILED) {
		perror("mmap");
		return 2;
	}
	memset(shm, 0, sizeof(*shm));

	fd = open(DEV_PATH, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open(%s): %s\n", DEV_PATH, strerror(errno));
		return 2;
	}

	/*
	 * Começa com durações de 1 s: o timer é armado com a duração do sinal
	 * atual, então durações antigas longas (até 3600 s) atrasariam a
	 * primeira troca para depois do fim do teste.
	 */
	acao = SEMAFORO_ACAO_INICIAR;
	if (ioctl(fd, SEMAFORO_IOC_GET_STATUS, &antes) < 0 ||
	    ioctl(fd, SEMAFORO_IOC_GET_DURACOES, &orig) < 0 ||
	    ioctl(fd, SEMAFORO_IOC_ZERAR_STATS) < 0 ||
	    ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &um_segundo) < 0 ||
	    ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao) < 0) {
		perror("ioctl inicial");
		return 2;
	}

	printf("Teste de concorrencia: %u processos x %u threads durante %u s\n",
	       n_proc, n_threads, n_segundos);
	fflush(stdout);

	clock_gettime(CLOCK_MONOTONIC, &prazo);
	prazo.tv_sec += n_segundos;

	for (i = 0; i < n_proc; i++) {
		pid_t pid = fork();

		if (pid < 0) {
			perror("fork");
			filhos_ok = 0;
			break;
		}
		if (pid == 0) {
			close(fd);
			_exit(processo_filho());
		}
	}

	for (;;) {
		int status;

		if (wait(&status) < 0) {
			if (errno == EINTR)
				continue;
			break; /* ECHILD: todos os filhos terminaram */
		}
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
			filhos_ok = 0;
	}

	if (ioctl(fd, SEMAFORO_IOC_GET_STATUS, &st) < 0) {
		perror("ioctl(GET_STATUS) final");
		return 2;
	}

	ops = shm->iteracoes;
	printf("Iteracoes completas: %llu (%.0f/s)\n", ops, (double)ops / n_segundos);
	printf("Erros de syscall/violacoes nas threads: %s\n",
	       filhos_ok ? "nenhum" : "HOUVE (ver stderr)");
	printf("Conferencia dos contadores (nenhum incremento pode ser perdido):\n");
	/* 3 ioctls por iteração + SET_DURACOES, INICIAR e GET_STATUS final do
	 * processo pai (ZERAR zerou o próprio contador). */
	falhas += conferir("chamadas_ioctl", 3 * ops + 3, st.chamadas_ioctl);
	falhas += conferir("escritas_dev", ops, st.escritas_dev);
	falhas += conferir("escritas_proc", ops, st.escritas_proc);
	falhas += conferir("leituras_dev", ops, st.leituras_dev);
	falhas += conferir("leituras_proc", ops, st.leituras_proc);
	/* Cada thread abre 1 fd fixo + 1 fd por leitura de /dev. */
	falhas += conferir("aberturas_total", shm->aberturas, st.aberturas_total);
	falhas += conferir("aberturas_ativas", 1, st.aberturas_ativas);
	falhas += conferir("transicoes (soma)",
			   st.verde_para_amarelo + st.amarelo_para_vermelho +
			   st.vermelho_para_verde, st.transicoes);
	/* Com durações <= 3 s e teste >= 4 s, o timer precisa ter trocado de sinal. */
	falhas += conferir_minimo("transicoes do timer", 1, st.transicoes);

	/* Restaura a configuração encontrada no início. */
	ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &orig);
	acao = antes.executando ? SEMAFORO_ACAO_INICIAR : SEMAFORO_ACAO_PAUSAR;
	ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao);
	close(fd);
	munmap(shm, sizeof(*shm));

	if (!filhos_ok || falhas) {
		printf("RESULTADO: FALHOU\n");
		return 1;
	}
	printf("RESULTADO: OK\n");
	return 0;
}
