#!/usr/bin/env bash
# Carrega o módulo semaforo_driver e valida /dev/semaforo e /proc/semaforo.
set -euo pipefail

MODULE_NAME="semaforo_driver"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"
KO_PATH="$REPO_ROOT/kernel/${MODULE_NAME}.ko"
DEV_PATH="/dev/semaforo"
PROC_PATH="/proc/semaforo"

if [[ $EUID -ne 0 ]]; then
    echo "Erro: execute este script como root (ex.: sudo $0)." >&2
    exit 1
fi

if [[ ! -f "$KO_PATH" ]]; then
    echo "Erro: módulo '$KO_PATH' não encontrado. Execute 'make' na raiz do repositório antes." >&2
    exit 1
fi

if lsmod | grep -q "^${MODULE_NAME} "; then
    echo "Aviso: o módulo '${MODULE_NAME}' já está carregado."
    exit 0
fi

echo "Carregando módulo ${KO_PATH}..."
insmod "$KO_PATH"

if [[ -e "$DEV_PATH" ]]; then
    # Libera leitura/escrita em /dev/semaforo para usuários não-root
    chmod 666 "$DEV_PATH"
    echo "Dispositivo criado em ${DEV_PATH} (permissões ajustadas para 666)."
else
    echo "Aviso: ${DEV_PATH} não foi encontrado após insmod." >&2
fi

if [[ -e "$PROC_PATH" ]]; then
    echo "Interface procfs criada em ${PROC_PATH}."
else
    echo "Aviso: ${PROC_PATH} não foi encontrado após insmod." >&2
fi

echo "Últimas mensagens do kernel (dmesg):"
dmesg | grep -i "semaforo" | tail -n 10 || true
