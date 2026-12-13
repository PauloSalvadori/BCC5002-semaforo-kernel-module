# Controlador de Semáforo Virtual (Kernel Module)

Projeto da disciplina **BCC5002 – Sistemas Operacionais** (UTFPR-CM): módulo carregável do kernel Linux em C que implementa um driver de dispositivo de caractere virtual (`/dev/semaforo`) para simular um controlador de semáforo de trânsito.

## Estrutura do Repositório

```text
.
├── Makefile                # Compilação e limpeza do módulo via Kbuild
├── kernel/
│   ├── Kbuild              # Configuração obj-m do módulo
│   └── semaforo_driver.c   # Código-fonte do driver (/dev/semaforo)
├── scripts/
│   ├── load.sh             # Carrega o módulo (insmod) e verifica /dev/semaforo
│   └── unload.sh           # Remove o módulo (rmmod) e verifica remoção
├── user/                   # Aplicação em espaço de usuário (etapa futura)
└── docs/                   # Documentação e relatório do projeto
```

## Compilação e Uso (Linux)

> Pré-requisitos: `build-essential` e headers do kernel (`linux-headers-$(uname -r)`).

```bash
# Compilar o módulo (gera kernel/semaforo_driver.ko)
make

# Carregar o módulo e criar /dev/semaforo
chmod +x scripts/load.sh scripts/unload.sh
sudo ./scripts/load.sh

# Consultar estado atual
cat /dev/semaforo

# Enviar comandos
echo "start" > /dev/semaforo
echo "green=10" > /dev/semaforo
echo "yellow=3" > /dev/semaforo
echo "red=8" > /dev/semaforo
echo "pause" > /dev/semaforo
echo "reset" > /dev/semaforo

# Remover o módulo e limpar artefatos
sudo ./scripts/unload.sh
make clean
```
