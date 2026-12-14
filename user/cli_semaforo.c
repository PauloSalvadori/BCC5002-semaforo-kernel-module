// SPDX-License-Identifier: GPL-2.0
/*
 * cli_semaforo.c - Cliente em espaço de usuário para /dev/semaforo.
 *
 * Interage com o driver usando apenas chamadas de sistema:
 * open(), read(), write(), ioctl() e close().
 *
 * Uso:
 *   cli_semaforo                       menu interativo
 *   cli_semaforo status                lê o relatório textual via read()
 *   cli_semaforo info                  estado + estatísticas via ioctl GET_STATUS
 *   cli_semaforo duracoes V A R        configura durações via ioctl SET_DURACOES
 *   cli_semaforo iniciar|pausar|reiniciar   controla o ciclo via ioctl CONTROLE
 *   cli_semaforo zerar                 zera estatísticas via ioctl ZERAR_STATS
 *   cli_semaforo enviar "<comando>"    envia comando textual via write()
 *   cli_semaforo monitor [N] [ms]      acompanha o semáforo N vezes a cada ms
 *   cli_semaforo testar-erros          bateria de testes de erro/limites
 *
 * Variável de ambiente SEMAFORO_DEV troca o caminho do dispositivo.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "semaforo_ioctl.h"

#define DEV_PADRAO "/dev/semaforo"
#define CMD_BUF_SIZE 64 /* mesmo limite do driver (CMD_BUF_SIZE) */

static const char *caminho_dev(void)
{
	const char *env = getenv("SEMAFORO_DEV");

	return (env && *env) ? env : DEV_PADRAO;
}

static int abrir_dev(void)
{
	int fd = open(caminho_dev(), O_RDWR);

	if (fd < 0)
		fprintf(stderr, "erro: open(%s): %s\n", caminho_dev(),
			strerror(errno));
	return fd;
}

static const char *nome_estado(uint32_t estado)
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

static const char *cor_estado(uint32_t estado)
{
	if (!isatty(STDOUT_FILENO))
		return "";
	switch (estado) {
	case SEMAFORO_ESTADO_VERDE:
		return "\033[1;32m";
	case SEMAFORO_ESTADO_AMARELO:
		return "\033[1;33m";
	case SEMAFORO_ESTADO_VERMELHO:
		return "\033[1;31m";
	default:
		return "";
	}
}

static const char *cor_reset(void)
{
	return isatty(STDOUT_FILENO) ? "\033[0m" : "";
}

/* Converte texto para uint32 com validação estrita (sem sinais, sem lixo). */
static int ler_u32(const char *s, uint32_t *out)
{
	char *fim;
	unsigned long v;

	if (!s || *s == '\0' || *s == '-')
		return -1;
	errno = 0;
	v = strtoul(s, &fim, 10);
	if (errno || *fim != '\0' || v > UINT32_MAX)
		return -1;
	*out = (uint32_t)v;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Operações                                                           */
/* ------------------------------------------------------------------ */

/*
 * Lê o relatório textual. Usa um descritor próprio porque o driver não
 * implementa llseek: cada abertura começa a leitura do offset 0.
 */
static int op_status(void)
{
	char buf[1024];
	ssize_t n;
	int fd = abrir_dev();

	if (fd < 0)
		return -1;

	while ((n = read(fd, buf, sizeof(buf) - 1)) > 0) {
		buf[n] = '\0';
		fputs(buf, stdout);
	}
	if (n < 0)
		fprintf(stderr, "erro: read(): %s\n", strerror(errno));

	close(fd);
	return n < 0 ? -1 : 0;
}

static int obter_status(int fd, struct semaforo_status *st)
{
	if (ioctl(fd, SEMAFORO_IOC_GET_STATUS, st) < 0) {
		fprintf(stderr, "erro: ioctl(GET_STATUS): %s\n", strerror(errno));
		return -1;
	}
	return 0;
}

static int op_info(int fd)
{
	struct semaforo_status st;

	if (obter_status(fd, &st) < 0)
		return -1;

	printf("Sinal atual     : %s%s%s\n", cor_estado(st.estado),
	       nome_estado(st.estado), cor_reset());
	printf("Ciclo           : %s\n", st.executando ? "ATIVO" : "PAUSADO");
	printf("Duracoes (s)    : verde=%u amarelo=%u vermelho=%u\n",
	       st.duracoes.verde, st.duracoes.amarelo, st.duracoes.vermelho);
	printf("Transicoes      : %llu (V->A=%llu, A->Vm=%llu, Vm->V=%llu)\n",
	       (unsigned long long)st.transicoes,
	       (unsigned long long)st.verde_para_amarelo,
	       (unsigned long long)st.amarelo_para_vermelho,
	       (unsigned long long)st.vermelho_para_verde);
	printf("Ciclos completos: %llu\n", (unsigned long long)st.ciclos_completos);
	printf("Aberturas       : total=%llu ativas=%llu\n",
	       (unsigned long long)st.aberturas_total,
	       (unsigned long long)st.aberturas_ativas);
	printf("Leituras        : dev=%llu proc=%llu\n",
	       (unsigned long long)st.leituras_dev,
	       (unsigned long long)st.leituras_proc);
	printf("Escritas        : dev=%llu proc=%llu\n",
	       (unsigned long long)st.escritas_dev,
	       (unsigned long long)st.escritas_proc);
	printf("Chamadas ioctl  : %llu\n", (unsigned long long)st.chamadas_ioctl);
	return 0;
}

static int op_duracoes(int fd, uint32_t v, uint32_t a, uint32_t r)
{
	struct semaforo_duracoes d = { .verde = v, .amarelo = a, .vermelho = r };

	if (ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d) < 0) {
		fprintf(stderr, "erro: ioctl(SET_DURACOES): %s%s\n", strerror(errno),
			errno == EINVAL ? " (cada duracao deve estar entre 1 e 3600 s)" : "");
		return -1;
	}
	printf("Duracoes configuradas: verde=%u amarelo=%u vermelho=%u\n", v, a, r);
	return 0;
}

static int op_controle(int fd, uint32_t acao)
{
	static const char *const nomes[] = { "", "iniciado", "pausado", "reiniciado" };

	if (ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao) < 0) {
		fprintf(stderr, "erro: ioctl(CONTROLE): %s\n", strerror(errno));
		return -1;
	}
	printf("Ciclo %s.\n", acao <= 3 ? nomes[acao] : "?");
	return 0;
}

static int op_zerar(int fd)
{
	if (ioctl(fd, SEMAFORO_IOC_ZERAR_STATS) < 0) {
		fprintf(stderr, "erro: ioctl(ZERAR_STATS): %s\n", strerror(errno));
		return -1;
	}
	printf("Estatisticas zeradas.\n");
	return 0;
}

static int op_enviar(int fd, const char *cmd)
{
	size_t len = strlen(cmd);
	ssize_t n = write(fd, cmd, len);

	if (n < 0) {
		fprintf(stderr, "erro: write(\"%s\"): %s\n", cmd, strerror(errno));
		return -1;
	}
	printf("Comando \"%s\" aceito (%zd bytes).\n", cmd, n);
	return 0;
}

static int op_monitor(int fd, unsigned int vezes, unsigned int intervalo_ms)
{
	struct timespec ts = {
		.tv_sec = intervalo_ms / 1000,
		.tv_nsec = (long)(intervalo_ms % 1000) * 1000000L,
	};
	unsigned int i;

	for (i = 0; i < vezes; i++) {
		struct semaforo_status st;

		if (obter_status(fd, &st) < 0)
			return -1;
		printf("[%3u] %s%-8s%s ciclo=%-7s transicoes=%llu ciclos=%llu\n",
		       i + 1, cor_estado(st.estado), nome_estado(st.estado),
		       cor_reset(), st.executando ? "ATIVO" : "PAUSADO",
		       (unsigned long long)st.transicoes,
		       (unsigned long long)st.ciclos_completos);
		fflush(stdout);
		if (i + 1 < vezes)
			nanosleep(&ts, NULL);
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Bateria de testes de erro e de estados-limite                       */
/* ------------------------------------------------------------------ */

static int testes_ok, testes_falha;

/*
 * Endereço inválido usado nos testes de -EFAULT. É volatile para que o
 * compilador não detecte (e avise sobre) o uso proposital do ponteiro.
 */
static volatile uintptr_t endereco_invalido = 1;

static void verificar(const char *nome, int ret, int errno_esperado)
{
	int obtido = ret < 0 ? errno : 0;

	if (obtido == errno_esperado) {
		testes_ok++;
		printf("  [ OK ] %-58s -> %s\n", nome,
		       errno_esperado ? strerrorname_np(errno_esperado) : "sucesso");
	} else {
		testes_falha++;
		printf("  [FAIL] %-58s -> esperado %s, obtido %s\n", nome,
		       errno_esperado ? strerrorname_np(errno_esperado) : "sucesso",
		       obtido ? strerrorname_np(obtido) : "sucesso");
	}
}

static void verificar_cond(const char *nome, int condicao)
{
	if (condicao) {
		testes_ok++;
		printf("  [ OK ] %s\n", nome);
	} else {
		testes_falha++;
		printf("  [FAIL] %s\n", nome);
	}
}

static int duracoes_iguais(const struct semaforo_duracoes *a,
			   const struct semaforo_duracoes *b)
{
	return a->verde == b->verde && a->amarelo == b->amarelo &&
	       a->vermelho == b->vermelho;
}

static int op_testar_erros(int fd)
{
	struct semaforo_status inicial;
	struct semaforo_duracoes orig, d, depois;
	char grande[CMD_BUF_SIZE + 1];
	char limite[CMD_BUF_SIZE];
	char buf[2048];
	uint32_t acao;
	ssize_t n;
	size_t total;
	int fd2;

	if (obter_status(fd, &inicial) < 0)
		return -1;
	if (ioctl(fd, SEMAFORO_IOC_GET_DURACOES, &orig) < 0) {
		perror("ioctl(GET_DURACOES)");
		return -1;
	}

	printf("== ioctl: validacao de parametros ==\n");
	d = (struct semaforo_duracoes){ 0, 2, 5, 0 };
	verificar("SET_DURACOES verde=0", ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d), EINVAL);
	d = (struct semaforo_duracoes){ 5, 2, 3601, 0 };
	verificar("SET_DURACOES vermelho=3601 (acima do maximo)",
		  ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d), EINVAL);
	d = (struct semaforo_duracoes){ 5, UINT32_MAX, 5, 0 };
	verificar("SET_DURACOES amarelo=UINT32_MAX",
		  ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d), EINVAL);
	d = (struct semaforo_duracoes){ 5, 2, 5, 1 };
	verificar("SET_DURACOES com campo reservado != 0",
		  ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d), EINVAL);
	ioctl(fd, SEMAFORO_IOC_GET_DURACOES, &depois);
	verificar_cond("duracoes inalteradas apos entradas invalidas",
		       duracoes_iguais(&orig, &depois));

	acao = 0;
	verificar("CONTROLE acao=0", ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao), EINVAL);
	acao = 99;
	verificar("CONTROLE acao=99", ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao), EINVAL);

	printf("== ioctl: ponteiros invalidos ==\n");
	verificar("GET_STATUS com ponteiro NULL",
		  ioctl(fd, SEMAFORO_IOC_GET_STATUS, NULL), EFAULT);
	verificar("GET_STATUS com ponteiro 0x1",
		  ioctl(fd, SEMAFORO_IOC_GET_STATUS, (void *)endereco_invalido), EFAULT);
	verificar("GET_DURACOES com ponteiro de kernel",
		  ioctl(fd, SEMAFORO_IOC_GET_DURACOES, (void *)0xffffffff81000000UL), EFAULT);
	verificar("SET_DURACOES com ponteiro NULL",
		  ioctl(fd, SEMAFORO_IOC_SET_DURACOES, NULL), EFAULT);
	verificar("CONTROLE com ponteiro NULL",
		  ioctl(fd, SEMAFORO_IOC_CONTROLE, NULL), EFAULT);
	ioctl(fd, SEMAFORO_IOC_GET_DURACOES, &depois);
	verificar_cond("duracoes inalteradas apos ponteiros invalidos",
		       duracoes_iguais(&orig, &depois));

	printf("== ioctl: comandos invalidos ==\n");
	verificar("magic number diferente (_IO('X', 1))", ioctl(fd, _IO('X', 1)), ENOTTY);
	verificar("numero de comando 0", ioctl(fd, _IO(SEMAFORO_IOC_MAGIC, 0)), ENOTTY);
	verificar("numero de comando acima de MAXNR",
		  ioctl(fd, _IO(SEMAFORO_IOC_MAGIC, SEMAFORO_IOC_MAXNR + 1)), ENOTTY);
	verificar("numero valido com direcao/tamanho errados",
		  ioctl(fd, _IOR(SEMAFORO_IOC_MAGIC, 1, uint64_t), buf), ENOTTY);

	printf("== ioctl: valores-limite aceitos ==\n");
	d = (struct semaforo_duracoes){ SEMAFORO_DURACAO_MIN, SEMAFORO_DURACAO_MIN,
					SEMAFORO_DURACAO_MIN, 0 };
	verificar("SET_DURACOES todos = minimo (1 s)",
		  ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d), 0);
	d = (struct semaforo_duracoes){ SEMAFORO_DURACAO_MAX, SEMAFORO_DURACAO_MAX,
					SEMAFORO_DURACAO_MAX, 0 };
	verificar("SET_DURACOES todos = maximo (3600 s)",
		  ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d), 0);
	acao = SEMAFORO_ACAO_PAUSAR;
	verificar("PAUSAR", ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao), 0);
	verificar("PAUSAR novamente (idempotente)", ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao), 0);
	acao = SEMAFORO_ACAO_INICIAR;
	verificar("INICIAR", ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao), 0);
	verificar("INICIAR novamente (idempotente)", ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao), 0);
	acao = SEMAFORO_ACAO_REINICIAR;
	verificar("REINICIAR", ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao), 0);
	{
		struct semaforo_status st;

		obter_status(fd, &st);
		verificar_cond("apos REINICIAR: sinal VERDE e ciclo ATIVO",
			       st.estado == SEMAFORO_ESTADO_VERDE && st.executando);
	}

	printf("== write(): comandos textuais invalidos ==\n");
	verificar("write \"foo\"", (int)write(fd, "foo", 3), EINVAL);
	verificar("write \"green=0\"", (int)write(fd, "green=0", 7), EINVAL);
	verificar("write \"red=3601\"", (int)write(fd, "red=3601", 8), EINVAL);
	verificar("write \"yellow=abc\"", (int)write(fd, "yellow=abc", 10), EINVAL);
	verificar("write \"green=\" (sem valor)", (int)write(fd, "green=", 6), EINVAL);
	verificar("write \"green=-5\"", (int)write(fd, "green=-5", 8), EINVAL);
	verificar("write apenas espacos", (int)write(fd, "   \n", 4), EINVAL);
	verificar("write com ponteiro invalido", (int)write(fd, (void *)endereco_invalido, 5), EFAULT);

	printf("== write(): tamanho no limite do buffer (%d bytes) ==\n", CMD_BUF_SIZE);
	memset(limite, ' ', sizeof(limite));
	memcpy(limite + sizeof(limite) - 1 - 7, "green=7", 7);
	verificar("write com 63 bytes (maximo aceito)",
		  (int)write(fd, limite, sizeof(limite) - 1), 0);
	memset(grande, 'a', sizeof(grande));
	verificar("write com 64 bytes (excede o buffer)",
		  (int)write(fd, grande, CMD_BUF_SIZE), EINVAL);

	printf("== read(): leituras parciais e fim de arquivo ==\n");
	fd2 = abrir_dev();
	if (fd2 >= 0) {
		total = 0;
		while (total < sizeof(buf) - 1 && (n = read(fd2, buf + total, 1)) == 1)
			total++;
		buf[total] = '\0';
		verificar_cond("leitura byte a byte reconstroi o relatorio completo",
			       total > 0 && strstr(buf, "Estado:") &&
			       strstr(buf, "Chamadas ioctl:"));
		verificar("read apos EOF retorna 0", (int)read(fd2, buf, sizeof(buf)), 0);
		close(fd2);
	}
	fd2 = abrir_dev();
	if (fd2 >= 0) {
		verificar("read com ponteiro invalido", (int)read(fd2, (void *)endereco_invalido, 16), EFAULT);
		close(fd2);
	}

	/* Restaura a configuração encontrada no início. */
	ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &orig);
	acao = inicial.executando ? SEMAFORO_ACAO_INICIAR : SEMAFORO_ACAO_PAUSAR;
	ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao);

	printf("\nResultado: %d ok, %d falha(s)\n", testes_ok, testes_falha);
	return testes_falha ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* Menu interativo                                                     */
/* ------------------------------------------------------------------ */

static int ler_linha(const char *prompt, char *buf, size_t tam)
{
	printf("%s", prompt);
	fflush(stdout);
	if (!fgets(buf, (int)tam, stdin))
		return -1;
	buf[strcspn(buf, "\n")] = '\0';
	return 0;
}

static int ler_numero(const char *prompt, uint32_t *out)
{
	char linha[64];

	for (;;) {
		if (ler_linha(prompt, linha, sizeof(linha)) < 0)
			return -1;
		if (ler_u32(linha, out) == 0)
			return 0;
		printf("Valor invalido, digite um inteiro nao negativo.\n");
	}
}

static int menu(int fd)
{
	char linha[128];

	for (;;) {
		printf("\n=== Semaforo virtual (%s) ===\n"
		       " 1) Consultar estado (read)\n"
		       " 2) Estado e estatisticas (ioctl)\n"
		       " 3) Configurar duracoes (ioctl)\n"
		       " 4) Iniciar ciclo\n"
		       " 5) Pausar ciclo\n"
		       " 6) Reiniciar ciclo\n"
		       " 7) Zerar estatisticas\n"
		       " 8) Enviar comando textual (write)\n"
		       " 9) Monitorar (10 leituras, 1 s)\n"
		       " 0) Sair\n", caminho_dev());
		if (ler_linha("Opcao: ", linha, sizeof(linha)) < 0)
			return 0;

		switch (linha[0]) {
		case '1':
			op_status();
			break;
		case '2':
			op_info(fd);
			break;
		case '3': {
			uint32_t v, a, r;

			if (ler_numero("Verde (s): ", &v) < 0 ||
			    ler_numero("Amarelo (s): ", &a) < 0 ||
			    ler_numero("Vermelho (s): ", &r) < 0)
				return 0;
			op_duracoes(fd, v, a, r);
			break;
		}
		case '4':
			op_controle(fd, SEMAFORO_ACAO_INICIAR);
			break;
		case '5':
			op_controle(fd, SEMAFORO_ACAO_PAUSAR);
			break;
		case '6':
			op_controle(fd, SEMAFORO_ACAO_REINICIAR);
			break;
		case '7':
			op_zerar(fd);
			break;
		case '8':
			if (ler_linha("Comando (start|pause|restart|reset|green=N|yellow=N|red=N): ",
				      linha, sizeof(linha)) == 0)
				op_enviar(fd, linha);
			break;
		case '9':
			op_monitor(fd, 10, 1000);
			break;
		case '0':
		case 'q':
			return 0;
		default:
			printf("Opcao invalida.\n");
		}
	}
}

static void uso(const char *prog)
{
	fprintf(stderr,
		"Uso: %s [comando]\n"
		"  (sem comando)           menu interativo\n"
		"  status                  relatorio textual via read()\n"
		"  info                    estado e estatisticas via ioctl\n"
		"  duracoes V A R          configura duracoes em segundos (1..3600)\n"
		"  iniciar | pausar | reiniciar\n"
		"  zerar                   zera as estatisticas\n"
		"  enviar \"<cmd>\"          envia comando textual via write()\n"
		"  monitor [N] [ms]        N leituras a cada ms (padrao 10, 1000)\n"
		"  testar-erros            bateria de testes de erro e limites\n"
		"Dispositivo: $SEMAFORO_DEV ou %s\n", prog, DEV_PADRAO);
}

int main(int argc, char *argv[])
{
	const char *cmd = argc > 1 ? argv[1] : "menu";
	int fd, ret = -1;

	if (strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0 ||
	    strcmp(cmd, "ajuda") == 0) {
		uso(argv[0]);
		return 0;
	}

	fd = abrir_dev();
	if (fd < 0)
		return 1;

	if (strcmp(cmd, "menu") == 0) {
		ret = menu(fd);
	} else if (strcmp(cmd, "status") == 0) {
		ret = op_status();
	} else if (strcmp(cmd, "info") == 0) {
		ret = op_info(fd);
	} else if (strcmp(cmd, "duracoes") == 0 && argc == 5) {
		uint32_t v, a, r;

		if (ler_u32(argv[2], &v) || ler_u32(argv[3], &a) || ler_u32(argv[4], &r))
			fprintf(stderr, "erro: duracoes devem ser inteiros nao negativos\n");
		else
			ret = op_duracoes(fd, v, a, r);
	} else if (strcmp(cmd, "iniciar") == 0) {
		ret = op_controle(fd, SEMAFORO_ACAO_INICIAR);
	} else if (strcmp(cmd, "pausar") == 0) {
		ret = op_controle(fd, SEMAFORO_ACAO_PAUSAR);
	} else if (strcmp(cmd, "reiniciar") == 0) {
		ret = op_controle(fd, SEMAFORO_ACAO_REINICIAR);
	} else if (strcmp(cmd, "zerar") == 0) {
		ret = op_zerar(fd);
	} else if (strcmp(cmd, "enviar") == 0 && argc == 3) {
		ret = op_enviar(fd, argv[2]);
	} else if (strcmp(cmd, "monitor") == 0 && argc <= 4) {
		uint32_t n = 10, ms = 1000;

		if ((argc > 2 && ler_u32(argv[2], &n)) ||
		    (argc > 3 && ler_u32(argv[3], &ms)))
			fprintf(stderr, "erro: argumentos de monitor invalidos\n");
		else
			ret = op_monitor(fd, n, ms);
	} else if (strcmp(cmd, "testar-erros") == 0) {
		ret = op_testar_erros(fd);
	} else {
		uso(argv[0]);
	}

	if (close(fd) < 0)
		perror("close");
	return ret < 0 ? 1 : 0;
}
