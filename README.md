# Controlador de Semáforo Virtual (Kernel Module)

Projeto da disciplina **BCC5002 – Sistemas Operacionais** (UTFPR-CM), solicitado pelo professor Rodrigo Campiolo: módulo carregável do kernel Linux em C que implementa um driver de dispositivo de caractere virtual (`/dev/semaforo`) e uma interface procfs (`/proc/semaforo`) para simular um controlador de semáforo de trânsito. A troca de sinais (VERDE → AMARELO → VERMELHO → VERDE) é feita automaticamente por um temporizador do kernel (`timer_list`).

O relatório técnico está em [`docs/relatorio.md`](docs/relatorio.md).

## Funcionalidades

| Requisito do trabalho | Como foi atendido |
|---|---|
| Módulo carregável em C | `kernel/semaforo_driver.c` (`module_init`/`module_exit`) |
| Interface em `/proc` | `/proc/semaforo`: leitura do estado/estatísticas e escrita de comandos |
| Arquivo em `/dev` | `/dev/semaforo`, criado com `alloc_chrdev_region` + `cdev` + `device_create` |
| `open`, `release`, `read`, `write` | `semaforo_open`, `semaforo_release`, `semaforo_read`, `semaforo_write` |
| ≥ 3 comandos `ioctl` | 5 comandos definidos em `kernel/semaforo_ioctl.h` |
| Programa em C usando `/dev` | `user/cli_semaforo.c` |
| Consistência em acesso concorrente | `mutex` para comandos + `spinlock` para estado, timer e contadores |
| Tratamento de erros e validação | `-EINVAL`, `-EFAULT`, `-ENOTTY`, `-ERESTARTSYS`; validação antes de aplicar |
| Estatísticas de utilização | transições, ciclos, aberturas, leituras, escritas, chamadas ioctl |
| Liberação dos recursos | `semaforo_exit` desfaz tudo em ordem inversa e encerra o timer |

## Estrutura do repositório

```text
.
├── Makefile                  # Alvos: all, module, user, clean, load, unload, test
├── kernel/
│   ├── Kbuild                # obj-m do módulo
│   ├── semaforo_driver.c     # Driver (/dev/semaforo e /proc/semaforo)
│   └── semaforo_ioctl.h      # Comandos ioctl e structs (compartilhado com user/)
├── user/
│   ├── Makefile              # Compila os programas com -Wall -Wextra
│   ├── cli_semaforo.c        # Cliente em C (menu, subcomandos e testes de erro)
│   └── teste_concorrencia.c  # Teste de estresse com processos e threads
├── scripts/
│   ├── load.sh               # insmod + permissões de /dev/semaforo
│   ├── unload.sh             # rmmod + verificação da remoção
│   └── testes.sh             # Bateria completa de testes (requer root)
└── docs/
    └── relatorio.md          # Relatório técnico
```

## Arquitetura do módulo

```text
 espaço de usuário     cli_semaforo / cat / echo          teste_concorrencia
                              │                                   │
              open/read/write/ioctl/close              read/write em /proc
 ─────────────────────────────┼───────────────────────────────────┼──────────
 kernel          /dev/semaforo (file_operations)     /proc/semaforo (proc_ops)
                              │                                   │
                              └──────────┬────────────────────────┘
                                         ▼
                       struct semaforo_dev (estado global)
                 cmd_mutex ─ serializa comandos (write/ioctl)
                 state_lock ─ spinlock: estado, durações, contadores
                                         ▲
                         timer_list ─────┘ (softirq) troca o sinal
```

* **Máquina de estados:** `VERDE → AMARELO → VERMELHO → VERDE`. Cada sinal dura o tempo configurado; ao expirar, o callback do timer avança o estado, atualiza os contadores e rearma o timer.
* **Sincronização:** o callback do timer roda em contexto de softirq e não pode dormir, por isso estado e contadores são protegidos por `spinlock` (`spin_lock_irqsave`). Comandos que precisam esperar o timer terminar (`timer_delete_sync`) são serializados por um `mutex`, e o spinlock nunca é mantido durante essa espera, evitando deadlock com o callback.
* **Snapshot:** leituras copiam todos os campos de uma vez, sob o spinlock, para uma `struct semaforo_snapshot`. A formatação e a cópia para o usuário acontecem fora da seção crítica.

## Compilação

Pré-requisitos: `build-essential` e headers do kernel (`linux-headers-$(uname -r)`).

```bash
make            # compila o módulo (kernel/semaforo_driver.ko) e os programas de user/
make module     # só o módulo
make user       # só os programas em C
make clean
```

## Carregamento e remoção

```bash
sudo ./scripts/load.sh      # insmod e chmod 666 /dev/semaforo
sudo ./scripts/unload.sh    # rmmod e confere a remoção de /dev e /proc
```

## Interface textual (`/dev/semaforo` e `/proc/semaforo`)

A leitura dos dois arquivos devolve o mesmo relatório (valores de exemplo):

```bash
cat /proc/semaforo
```

```text
Estado: VERDE
Sinal atual: VERDE
Ciclo: ATIVO
Duracoes (s): verde=5, amarelo=2, vermelho=5
Transicoes: 3 (verde->amarelo=1, amarelo->vermelho=1, vermelho->verde=1)
Ciclos completos: 1
Aberturas (/dev): total=2, ativas=0
Leituras: total=4 (dev=1, proc=3)
Escritas: total=2 (dev=1, proc=1)
Chamadas ioctl: 0
```

Comandos aceitos na escrita (em qualquer um dos dois arquivos):

| Comando | Efeito |
|---|---|
| `start` | inicia/retoma o ciclo a partir do sinal atual |
| `pause` | pausa o ciclo no sinal atual |
| `restart` | volta ao VERDE e reinicia o ciclo |
| `reset` | para o ciclo e restaura durações padrão (5/2/5 s) e contadores de transição |
| `green=N`, `yellow=N`, `red=N` | duração do sinal em segundos, `1 ≤ N ≤ 3600` |

```bash
echo start    > /dev/semaforo
echo green=10 > /proc/semaforo
echo pause    > /dev/semaforo
```

Comandos desconhecidos, valores fora do intervalo ou com mais de 63 bytes retornam `EINVAL` (`echo: write error: Invalid argument`).

## Comandos `ioctl`

Definidos em [`kernel/semaforo_ioctl.h`](kernel/semaforo_ioctl.h) (magic number `'S'`):

| Comando | Tipo | Argumento | Descrição |
|---|---|---|---|
| `SEMAFORO_IOC_SET_DURACOES` | `_IOW` | `struct semaforo_duracoes` | Define as três durações de uma vez (atômico) |
| `SEMAFORO_IOC_GET_DURACOES` | `_IOR` | `struct semaforo_duracoes` | Consulta as durações |
| `SEMAFORO_IOC_CONTROLE` | `_IOW` | `__u32` (`INICIAR`=1, `PAUSAR`=2, `REINICIAR`=3) | Controla o ciclo |
| `SEMAFORO_IOC_GET_STATUS` | `_IOR` | `struct semaforo_status` | Estado atual e todas as estatísticas |
| `SEMAFORO_IOC_ZERAR_STATS` | `_IO` | — | Zera os contadores |

Erros retornados:

| errno | Situação |
|---|---|
| `EINVAL` | duração fora de `[1, 3600]`, campo `reservado ≠ 0` ou ação inválida; o estado não é alterado |
| `EFAULT` | ponteiro inválido (`copy_from_user`/`copy_to_user` falhou) |
| `ENOTTY` | comando que não pertence ao driver (magic ou número errado) |
| `EINTR` | chamada interrompida por sinal enquanto esperava o mutex |

Exemplo em C:

```c
#include <fcntl.h>
#include <sys/ioctl.h>
#include "semaforo_ioctl.h"

int fd = open("/dev/semaforo", O_RDWR);
struct semaforo_duracoes d = { .verde = 10, .amarelo = 3, .vermelho = 8 };
ioctl(fd, SEMAFORO_IOC_SET_DURACOES, &d);

__u32 acao = SEMAFORO_ACAO_INICIAR;
ioctl(fd, SEMAFORO_IOC_CONTROLE, &acao);

struct semaforo_status st;
ioctl(fd, SEMAFORO_IOC_GET_STATUS, &st);
close(fd);
```

## Cliente em C (`user/cli_semaforo`)

Sem argumentos abre um menu interativo. Também aceita subcomandos:

```bash
./user/cli_semaforo                    # menu interativo
./user/cli_semaforo status             # relatório via read()
./user/cli_semaforo info               # estado e estatísticas via ioctl
./user/cli_semaforo duracoes 10 3 8    # SET_DURACOES
./user/cli_semaforo iniciar            # também: pausar, reiniciar
./user/cli_semaforo zerar              # ZERAR_STATS
./user/cli_semaforo enviar "red=7"     # comando textual via write()
./user/cli_semaforo monitor 20 500     # 20 leituras a cada 500 ms
./user/cli_semaforo testar-erros       # testes de erro e de limites
```

A variável `SEMAFORO_DEV` permite apontar outro caminho de dispositivo.

## Testes

```bash
make && sudo ./scripts/testes.sh            # ou: make test
sudo ./scripts/testes.sh 20 8 8 10          # ciclos insmod, processos, threads, segundos
```

O script executa:

1. ciclos de `insmod`/`rmmod`, conferindo que `/dev/semaforo`, `/proc/semaforo`, `/sys/class/semaforo_class` e a entrada em `/proc/devices` são criados e removidos;
2. testes funcionais de `read`, `write` e de cada `ioctl`, incluindo a troca automática de sinais;
3. `cli_semaforo testar-erros`: parâmetros inválidos, ponteiros inválidos, comandos `ioctl` inexistentes, valores-limite (1 e 3600 s), escrita de 63 e 64 bytes, leitura byte a byte e após o EOF;
4. `teste_concorrencia`: processos × threads chamando `ioctl`, `read` e `write` em `/dev` e `/proc` durante alguns segundos, enquanto o timer troca os sinais; confere que as três durações nunca aparecem parcialmente atualizadas, que nenhum incremento de contador é perdido e que o timer trocou de sinal;
5. `rmmod` com o dispositivo aberto (deve ser recusado);
6. varredura do `dmesg` por `BUG`/`WARNING`/`Oops` e, se o kernel tiver `CONFIG_DEBUG_KMEMLEAK`, do `kmemleak`.

## Equipe

* Paulo Henrique Salvadori Junior
* Felipe Evangelista Gomes
* Ana Luiza S. Macowski
