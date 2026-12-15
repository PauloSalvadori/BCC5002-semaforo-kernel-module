// SPDX-License-Identifier: GPL-2.0
/*
 * semaforo_cli.c - Aplicação em espaço de usuário para controle e consulta do
 * dispositivo /dev/semaforo (Projeto BCC5002 - Sistemas Operacionais).
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "semaforo_ioctl.h"

#define DEVICE_PATH "/dev/semaforo"
#define IO_BUF_SIZE 1024

/* Flag alterada pelo handler de SIGINT para encerrar o modo monitor. */
static volatile sig_atomic_t monitor_active = 1;

static void handle_sigint(int sig)
{
	(void)sig;
	monitor_active = 0;
}

static const char *estado_nome(__u32 estado)
{
	switch (estado) {
	case SEMAFORO_ESTADO_VERDE:
		return "VERDE";
	case SEMAFORO_ESTADO_AMARELO:
		return "AMARELO";
	case SEMAFORO_ESTADO_VERMELHO:
		return "VERMELHO";
	default:
		return "DESCONHECIDO";
	}
}

static int open_device(int flags)
{
	int fd = open(DEVICE_PATH, flags);

	if (fd < 0) {
		fprintf(stderr, "Erro ao abrir %s: %s\n",
			DEVICE_PATH, strerror(errno));
		if (errno == ENOENT) {
			fprintf(stderr,
				"Verifique se o módulo foi carregado (sudo ./scripts/load.sh).\n");
		}
	}
	return fd;
}

/* Converte string decimal estrita para __u32, rejeitando negativos e lixo no fim. */
static int parse_u32(const char *str, __u32 *out)
{
	char *end = NULL;
	unsigned long val;

	if (!str || *str == '\0' || *str == '-')
		return -1;

	errno = 0;
	val = strtoul(str, &end, 10);
	if (errno != 0 || end == str || *end != '\0' || val > UINT_MAX)
		return -1;

	*out = (__u32)val;
	return 0;
}

static int cmd_status(int fd)
{
	struct semaforo_status st;

	if (ioctl(fd, SEMAFORO_IOC_GET_STATUS, &st) < 0) {
		perror("ioctl(SEMAFORO_IOC_GET_STATUS)");
		return -1;
	}

	printf("=== Status do Semaforo (via ioctl) ===\n");
	printf("Estado efetivo : %s\n",
	       st.executando ? estado_nome(st.estado) : "PAUSADO");
	printf("Sinal atual    : %s\n", estado_nome(st.estado));
	printf("Ciclo          : %s\n", st.executando ? "ATIVO" : "PAUSADO");
	printf("Duracoes (s)   : verde=%u, amarelo=%u, vermelho=%u\n",
	       st.duracoes.verde, st.duracoes.amarelo, st.duracoes.vermelho);
	printf("Transicoes     : %llu (V->A=%llu, A->Vm=%llu, Vm->V=%llu)\n",
	       (unsigned long long)st.transicoes,
	       (unsigned long long)st.verde_para_amarelo,
	       (unsigned long long)st.amarelo_para_vermelho,
	       (unsigned long long)st.vermelho_para_verde);
	printf("Ciclos comp.   : %llu\n",
	       (unsigned long long)st.ciclos_completos);
	printf("Aberturas      : total=%llu, ativas=%llu\n",
	       (unsigned long long)st.aberturas_total,
	       (unsigned long long)st.aberturas_ativas);
	printf("Leituras       : dev=%llu, proc=%llu\n",
	       (unsigned long long)st.leituras_dev,
	       (unsigned long long)st.leituras_proc);
	printf("Escritas       : dev=%llu, proc=%llu\n",
	       (unsigned long long)st.escritas_dev,
	       (unsigned long long)st.escritas_proc);
	printf("Chamadas ioctl : %llu\n",
	       (unsigned long long)st.chamadas_ioctl);
	return 0;
}

/* Abre um fd dedicado para garantir leitura completa a partir do início (*ppos=0). */
static int cmd_raw_read(void)
{
	char buf[IO_BUF_SIZE];
	ssize_t n;
	int fd = open_device(O_RDONLY);

	if (fd < 0)
		return -1;

	printf("=== Leitura direta de %s (read) ===\n", DEVICE_PATH);
	while ((n = read(fd, buf, sizeof(buf) - 1)) > 0) {
		buf[n] = '\0';
		fputs(buf, stdout);
	}

	if (n < 0) {
		perror("read");
		close(fd);
		return -1;
	}

	close(fd);
	return 0;
}

static int cmd_control(int fd, __u32 acao, const char *desc)
{
	if (ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao) < 0) {
		perror("ioctl(SEMAFORO_IOC_CONTROLE)");
		return -1;
	}

	printf("Comando '%s' executado com sucesso.\n", desc);
	return 0;
}

static int cmd_get_durations(int fd)
{
	struct semaforo_duracoes d;

	if (ioctl(fd, SEMAFORO_IOC_GET_DURACOES, &d) < 0) {
		perror("ioctl(SEMAFORO_IOC_GET_DURACOES)");
		return -1;
	}

	printf("Duracoes configuradas (s): verde=%u, amarelo=%u, vermelho=%u\n",
	       d.verde, d.amarelo, d.vermelho);
	return 0;
}

/* Configura durações mantendo o campo reservado zerado conforme contrato ioctl. */
static int cmd_set_durations(int fd, __u32 verde, __u32 amarelo, __u32 vermelho)
{
	struct semaforo_duracoes d = {
		.verde = verde,
		.amarelo = amarelo,
		.vermelho = vermelho,
		.reservado = 0,
	};

	if (ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d) < 0) {
		perror("ioctl(SEMAFORO_IOC_SET_DURACOES)");
		return -1;
	}

	printf("Duracoes atualizadas: verde=%us, amarelo=%us, vermelho=%us.\n",
	       d.verde, d.amarelo, d.vermelho);
	return 0;
}

static int cmd_zero_stats(int fd)
{
	if (ioctl(fd, SEMAFORO_IOC_ZERAR_STATS) < 0) {
		perror("ioctl(SEMAFORO_IOC_ZERAR_STATS)");
		return -1;
	}

	printf("Estatisticas zeradas com sucesso.\n");
	return 0;
}

static int cmd_write_text(int fd, const char *text)
{
	size_t len;
	ssize_t written;

	if (!text || *text == '\0') {
		fprintf(stderr, "Comando de escrita vazio.\n");
		return -1;
	}

	len = strlen(text);
	written = write(fd, text, len);
	if (written < 0) {
		perror("write");
		return -1;
	}

	printf("Comando '%s' enviado via write() (%zd bytes).\n", text, written);
	return 0;
}

/* Consulta o estado periodicamente até o limite de segundos ou Ctrl+C (SIGINT). */
static int cmd_monitor(int fd, unsigned int seconds)
{
	struct sigaction sa;
	struct semaforo_status st;
	unsigned int elapsed = 0;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handle_sigint;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);

	monitor_active = 1;
	printf("Monitorando %s (%s). Pressione Ctrl+C para encerrar.\n",
	       DEVICE_PATH,
	       seconds > 0 ? "tempo limitado" : "continuo");

	while (monitor_active && (seconds == 0 || elapsed < seconds)) {
		if (ioctl(fd, SEMAFORO_IOC_GET_STATUS, &st) < 0) {
			if (errno == EINTR && !monitor_active)
				break;
			perror("ioctl(SEMAFORO_IOC_GET_STATUS)");
			return -1;
		}

		printf("[%3us] Ciclo: %-7s | Sinal: %-8s | Transicoes: %llu | Ciclos: %llu\n",
		       elapsed,
		       st.executando ? "ATIVO" : "PAUSADO",
		       estado_nome(st.estado),
		       (unsigned long long)st.transicoes,
		       (unsigned long long)st.ciclos_completos);
		fflush(stdout);

		sleep(1);
		elapsed++;
	}

	printf("Monitoramento finalizado.\n");
	return 0;
}

static void print_usage(const char *prog)
{
	printf("Uso: %s [comando [argumentos]]\n\n"
	       "Sem argumentos, inicia o menu interativo.\n\n"
	       "Comandos disponíveis:\n"
	       "  status                  Exibe estado e estatísticas via ioctl\n"
	       "  read                    Lê o dispositivo diretamente via read()\n"
	       "  start                   Inicia/retoma o ciclo (ioctl)\n"
	       "  pause                   Pausa o ciclo (ioctl)\n"
	       "  restart                 Reinicia o ciclo a partir do VERDE (ioctl)\n"
	       "  durations               Consulta as durações configuradas (ioctl)\n"
	       "  set <v> <a> <vm>        Define durações em segundos (%u..%u)\n"
	       "  zero                    Zera estatísticas do dispositivo (ioctl)\n"
	       "  write <texto>           Envia comando textual via write() (ex: reset)\n"
	       "  monitor [segundos]      Monitora transições a cada 1s (0 = contínuo)\n"
	       "  help                    Mostra esta ajuda\n",
	       prog, SEMAFORO_DURACAO_MIN, SEMAFORO_DURACAO_MAX);
}

static int read_line(char *buf, size_t size)
{
	size_t len;

	if (!fgets(buf, (int)size, stdin))
		return -1;

	len = strlen(buf);
	if (len > 0 && buf[len - 1] == '\n')
		buf[len - 1] = '\0';
	return 0;
}

/* Loop do menu interativo usando um único fd O_RDWR aberto durante a sessão. */
static int run_interactive(int fd)
{
	char line[128];

	for (;;) {
		__u32 opc = 0;

		printf("\n--- Controlador de Semaforo (%s) ---\n"
		       " 1. Consultar status (ioctl)\n"
		       " 2. Ler texto do dispositivo (read)\n"
		       " 3. Iniciar ciclo (start)\n"
		       " 4. Pausar ciclo (pause)\n"
		       " 5. Reiniciar ciclo no VERDE (restart)\n"
		       " 6. Configurar duracoes (verde, amarelo, vermelho)\n"
		       " 7. Consultar duracoes\n"
		       " 8. Zerar estatisticas\n"
		       " 9. Enviar comando textual (write)\n"
		       "10. Monitorar transicoes\n"
		       " 0. Sair\n"
		       "Escolha: ", DEVICE_PATH);
		fflush(stdout);

		if (read_line(line, sizeof(line)) < 0)
			break;
		if (parse_u32(line, &opc) < 0) {
			printf("Opcao invalida.\n");
			continue;
		}

		switch (opc) {
		case 0:
			return 0;
		case 1:
			cmd_status(fd);
			break;
		case 2:
			cmd_raw_read();
			break;
		case 3:
			cmd_control(fd, SEMAFORO_ACAO_INICIAR, "iniciar");
			break;
		case 4:
			cmd_control(fd, SEMAFORO_ACAO_PAUSAR, "pausar");
			break;
		case 5:
			cmd_control(fd, SEMAFORO_ACAO_REINICIAR, "reiniciar");
			break;
		case 6: {
			char s_v[32], s_a[32], s_vm[32];
			__u32 v, a, vm;

			printf("Duracao VERDE (s): ");
			fflush(stdout);
			if (read_line(s_v, sizeof(s_v)) < 0)
				return 0;
			printf("Duracao AMARELO (s): ");
			fflush(stdout);
			if (read_line(s_a, sizeof(s_a)) < 0)
				return 0;
			printf("Duracao VERMELHO (s): ");
			fflush(stdout);
			if (read_line(s_vm, sizeof(s_vm)) < 0)
				return 0;

			if (parse_u32(s_v, &v) < 0 ||
			    parse_u32(s_a, &a) < 0 ||
			    parse_u32(s_vm, &vm) < 0) {
				fprintf(stderr, "Valores invalidos.\n");
				break;
			}
			cmd_set_durations(fd, v, a, vm);
			break;
		}
		case 7:
			cmd_get_durations(fd);
			break;
		case 8:
			cmd_zero_stats(fd);
			break;
		case 9:
			printf("Comando (ex: start, pause, restart, reset, green=10): ");
			fflush(stdout);
			if (read_line(line, sizeof(line)) < 0)
				return 0;
			cmd_write_text(fd, line);
			break;
		case 10: {
			__u32 secs = 10;

			printf("Segundos para monitorar (0 = ate Ctrl+C): ");
			fflush(stdout);
			if (read_line(line, sizeof(line)) < 0)
				return 0;
			if (line[0] != '\0' && parse_u32(line, &secs) < 0) {
				fprintf(stderr, "Tempo invalido.\n");
				break;
			}
			cmd_monitor(fd, secs);
			break;
		}
		default:
			printf("Opcao invalida.\n");
			break;
		}
	}

	return 0;
}

int main(int argc, char **argv)
{
	int fd;
	int rc = 0;

	if (argc >= 2 && (strcmp(argv[1], "help") == 0 ||
			  strcmp(argv[1], "-h") == 0 ||
			  strcmp(argv[1], "--help") == 0)) {
		print_usage(argv[0]);
		return EXIT_SUCCESS;
	}

	/* "read" usa apenas O_RDONLY em cmd_raw_read sem exigir escrita no dispositivo. */
	if (argc == 2 && (strcmp(argv[1], "read") == 0 ||
			  strcmp(argv[1], "raw") == 0)) {
		return cmd_raw_read() == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
	}

	fd = open_device(O_RDWR);
	if (fd < 0)
		return EXIT_FAILURE;

	if (argc == 1) {
		rc = run_interactive(fd);
	} else if (strcmp(argv[1], "status") == 0 && argc == 2) {
		rc = cmd_status(fd);
	} else if ((strcmp(argv[1], "start") == 0 ||
		    strcmp(argv[1], "iniciar") == 0) && argc == 2) {
		rc = cmd_control(fd, SEMAFORO_ACAO_INICIAR, "start");
	} else if ((strcmp(argv[1], "pause") == 0 ||
		    strcmp(argv[1], "pausar") == 0) && argc == 2) {
		rc = cmd_control(fd, SEMAFORO_ACAO_PAUSAR, "pause");
	} else if ((strcmp(argv[1], "restart") == 0 ||
		    strcmp(argv[1], "reiniciar") == 0) && argc == 2) {
		rc = cmd_control(fd, SEMAFORO_ACAO_REINICIAR, "restart");
	} else if ((strcmp(argv[1], "durations") == 0 ||
		    strcmp(argv[1], "duracoes") == 0) && argc == 2) {
		rc = cmd_get_durations(fd);
	} else if (strcmp(argv[1], "set") == 0 && argc == 5) {
		__u32 v, a, vm;

		if (parse_u32(argv[2], &v) < 0 ||
		    parse_u32(argv[3], &a) < 0 ||
		    parse_u32(argv[4], &vm) < 0) {
			fprintf(stderr, "Erro: duracoes devem ser inteiros positivos.\n");
			rc = -1;
		} else {
			rc = cmd_set_durations(fd, v, a, vm);
		}
	} else if ((strcmp(argv[1], "zero") == 0 ||
		    strcmp(argv[1], "zerar") == 0) && argc == 2) {
		rc = cmd_zero_stats(fd);
	} else if ((strcmp(argv[1], "write") == 0 ||
		    strcmp(argv[1], "cmd") == 0) && argc == 3) {
		rc = cmd_write_text(fd, argv[2]);
	} else if ((strcmp(argv[1], "monitor") == 0 ||
		    strcmp(argv[1], "watch") == 0) && argc <= 3) {
		__u32 secs = 0;

		if (argc == 3 && parse_u32(argv[2], &secs) < 0) {
			fprintf(stderr, "Erro: duracao do monitor invalida.\n");
			rc = -1;
		} else {
			rc = cmd_monitor(fd, secs);
		}
	} else {
		fprintf(stderr, "Uso invalido.\n");
		print_usage(argv[0]);
		rc = -1;
	}

	close(fd);
	return rc == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
