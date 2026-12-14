/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * semaforo_ioctl.h - Interface ioctl do controlador de semáforo virtual.
 *
 * Header compartilhado entre o driver (kernel/semaforo_driver.c) e as
 * aplicações em espaço de usuário (user/). Usa apenas tipos de tamanho fixo
 * (__u32/__u64) para que o layout das structs seja idêntico em 32 e 64 bits.
 *
 * Comandos disponíveis:
 *
 *   SEMAFORO_IOC_SET_DURACOES  _IOW  configura as durações (s) dos 3 sinais
 *   SEMAFORO_IOC_GET_DURACOES  _IOR  consulta as durações atuais
 *   SEMAFORO_IOC_CONTROLE      _IOW  INICIAR / PAUSAR / REINICIAR o ciclo
 *   SEMAFORO_IOC_GET_STATUS    _IOR  estado atual + estatísticas de uso
 *   SEMAFORO_IOC_ZERAR_STATS   _IO   zera os contadores de estatísticas
 *
 * Códigos de erro retornados (errno no espaço de usuário):
 *
 *   ENOTTY  comando desconhecido (magic number ou número fora do intervalo)
 *   EFAULT  ponteiro de argumento inválido (copy_from_user/copy_to_user falhou)
 *   EINVAL  duração fora de [SEMAFORO_DURACAO_MIN, SEMAFORO_DURACAO_MAX],
 *           campo reservado diferente de zero ou ação de controle inválida
 *   EINTR   chamada interrompida por sinal enquanto aguardava o mutex
 */
#ifndef SEMAFORO_IOCTL_H
#define SEMAFORO_IOCTL_H

#include <linux/ioctl.h>
#include <linux/types.h>

/* Magic number escolhido para o driver (não conflita com os usados pelos drivers comuns). */
#define SEMAFORO_IOC_MAGIC 'S'

/* Limites de validação das durações, em segundos. */
#define SEMAFORO_DURACAO_MIN 1U
#define SEMAFORO_DURACAO_MAX 3600U

/* Estados do semáforo (campo semaforo_status.estado). */
enum semaforo_estado {
	SEMAFORO_ESTADO_VERDE    = 0,
	SEMAFORO_ESTADO_AMARELO  = 1,
	SEMAFORO_ESTADO_VERMELHO = 2,
};

/* Ações aceitas por SEMAFORO_IOC_CONTROLE. */
enum semaforo_acao {
	SEMAFORO_ACAO_INICIAR   = 1, /* inicia/retoma o ciclo a partir do sinal atual */
	SEMAFORO_ACAO_PAUSAR    = 2, /* congela o ciclo no sinal atual */
	SEMAFORO_ACAO_REINICIAR = 3, /* volta ao VERDE e (re)inicia o ciclo */
};

/* Durações dos sinais, em segundos. */
struct semaforo_duracoes {
	__u32 verde;
	__u32 amarelo;
	__u32 vermelho;
	__u32 reservado; /* deve ser 0; mantém o tamanho múltiplo de 8 */
};

/* Fotografia consistente do estado e das estatísticas do dispositivo. */
struct semaforo_status {
	__u32 estado;     /* enum semaforo_estado */
	__u32 executando; /* 1 = ciclo ativo, 0 = pausado */
	struct semaforo_duracoes duracoes;

	/* Mudanças de estado. */
	__u64 transicoes;
	__u64 verde_para_amarelo;
	__u64 amarelo_para_vermelho;
	__u64 vermelho_para_verde;
	__u64 ciclos_completos;

	/* Estatísticas de utilização. */
	__u64 aberturas_total;
	__u64 aberturas_ativas;
	__u64 leituras_dev;
	__u64 leituras_proc;
	__u64 escritas_dev;
	__u64 escritas_proc;
	__u64 chamadas_ioctl;
};

#define SEMAFORO_IOC_SET_DURACOES _IOW(SEMAFORO_IOC_MAGIC, 1, struct semaforo_duracoes)
#define SEMAFORO_IOC_GET_DURACOES _IOR(SEMAFORO_IOC_MAGIC, 2, struct semaforo_duracoes)
#define SEMAFORO_IOC_CONTROLE     _IOW(SEMAFORO_IOC_MAGIC, 3, __u32)
#define SEMAFORO_IOC_GET_STATUS   _IOR(SEMAFORO_IOC_MAGIC, 4, struct semaforo_status)
#define SEMAFORO_IOC_ZERAR_STATS  _IO(SEMAFORO_IOC_MAGIC, 5)

#define SEMAFORO_IOC_MAXNR 5

#endif /* SEMAFORO_IOCTL_H */
