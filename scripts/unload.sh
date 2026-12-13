#!/usr/bin/env bash
set -euo pipefail

MODULE_NAME="semaforo_driver"
DEV_PATH="/dev/semaforo"

if [[ $EUID -ne 0 ]]; then
    echo "Erro: execute este script como root (ex.: sudo $0)." >&2
    exit 1
fi

if ! lsmod | grep -q "^${MODULE_NAME} "; then
    echo "Aviso: o módulo '${MODULE_NAME}' não está carregado."
    exit 0
fi

echo "Removendo módulo ${MODULE_NAME}..."
rmmod "$MODULE_NAME"

if [[ ! -e "$DEV_PATH" ]]; then
    echo "Dispositivo ${DEV_PATH} removido com sucesso."
else
    echo "Aviso: ${DEV_PATH} ainda existe após rmmod." >&2
fi

echo "Últimas mensagens do kernel (dmesg):"
dmesg | grep -i "semaforo" | tail -n 10 || true
