# Controlador de Semáforo Virtual (Kernel Module)

Projeto da disciplina **BCC5002 – Sistemas Operacionais** (UTFPR-CM), solicitado pelo professor Rodrigo Campiolo: módulo carregável do kernel Linux em C que implementa um driver de dispositivo de caractere virtual (`/dev/semaforo`), interface procfs (`/proc/semaforo`) e controle via `ioctl` para simular um controlador de semáforo de trânsito com transição automática via temporizador do kernel (`timer_list`), acompanhado de aplicação em espaço de usuário (`user/semaforo_cli`).

## Estrutura do Repositório

```text
.
├── Makefile                # Compilação do módulo (Kbuild) e da CLI de usuário
├── kernel/
│   ├── Kbuild              # Configuração obj-m do módulo
│   ├── semaforo_driver.c   # Código-fonte do driver (/dev/semaforo e /proc/semaforo)
│   └── semaforo_ioctl.h    # Definições ioctl compartilhadas (kernel e user space)
├── scripts/
│   ├── load.sh             # Carrega o módulo (insmod) e verifica /dev e /proc
│   └── unload.sh           # Remove o módulo (rmmod) e verifica remoção
├── user/
│   └── semaforo_cli.c      # Aplicação em C para interagir com /dev/semaforo
└── docs/                   # Documentação e relatório do projeto
```

## Compilação e Carga (Linux)

> Pré-requisitos: `build-essential` e headers do kernel (`linux-headers-$(uname -r)`).

```bash
# Compilar o módulo (kernel/semaforo_driver.ko) e a CLI (user/semaforo_cli)
make

# Carregar o módulo e criar /dev/semaforo e /proc/semaforo
chmod +x scripts/load.sh scripts/unload.sh
sudo ./scripts/load.sh
```

## Uso via `/dev/semaforo` e `/proc/semaforo`

```bash
# Consultar estado atual e estatísticas (via /dev ou /proc)
cat /dev/semaforo
cat /proc/semaforo

# Enviar comandos textuais (via /dev/semaforo ou /proc/semaforo)
echo "start" > /dev/semaforo
echo "green=10" > /proc/semaforo
echo "yellow=3" > /proc/semaforo
echo "red=8" > /proc/semaforo
echo "pause" > /proc/semaforo
echo "restart" > /proc/semaforo
echo "reset" > /proc/semaforo
```

- `start`: inicia ou retoma o ciclo a partir do sinal atual.
- `pause`: congela o ciclo preservando sinal, durações e contadores.
- `restart`: retorna ao `VERDE` e inicia o ciclo preservando durações e estatísticas.
- `reset`: interrompe o ciclo e restaura estado, durações padrão (`5s`, `2s`, `5s`) e contadores de transição.

## Uso via Aplicação em Espaço de Usuário (`user/semaforo_cli`)

A aplicação [semaforo_cli.c](user/semaforo_cli.c) interage com `/dev/semaforo` utilizando `open()`, `read()`, `write()` e os comandos `ioctl` definidos em [semaforo_ioctl.h](kernel/semaforo_ioctl.h):

```bash
# Modo interativo (menu)
./user/semaforo_cli

# Modo por subcomandos
./user/semaforo_cli status
./user/semaforo_cli read
./user/semaforo_cli set 10 3 8
./user/semaforo_cli durations
./user/semaforo_cli start
./user/semaforo_cli monitor 15
./user/semaforo_cli pause
./user/semaforo_cli restart
./user/semaforo_cli write reset
./user/semaforo_cli zero
```

### Comandos `ioctl` disponíveis (`kernel/semaforo_ioctl.h`)

- `SEMAFORO_IOC_SET_DURACOES`: configura as durações (`verde`, `amarelo`, `vermelho`, entre `1` e `3600` s).
- `SEMAFORO_IOC_GET_DURACOES`: consulta as durações configuradas.
- `SEMAFORO_IOC_CONTROLE`: envia `SEMAFORO_ACAO_INICIAR`, `SEMAFORO_ACAO_PAUSAR` ou `SEMAFORO_ACAO_REINICIAR`.
- `SEMAFORO_IOC_GET_STATUS`: obtém estado atual, ciclo e estatísticas completas.
- `SEMAFORO_IOC_ZERAR_STATS`: zera os contadores de estatísticas do dispositivo.

## Remoção e Limpeza

```bash
# Remover o módulo e limpar artefatos gerados
sudo ./scripts/unload.sh
make clean
```
