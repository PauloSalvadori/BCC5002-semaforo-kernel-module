#!/usr/bin/env bash
# Bateria de testes do módulo semaforo_driver.
#
#   1. Ciclos repetidos de insmod/rmmod, conferindo criação e remoção de
#      /dev/semaforo, /proc/semaforo, classe em /sys e região chrdev.
#   2. Testes funcionais pelo cliente em C (read/write/ioctl).
#   3. Testes de erro e estados-limite (cli_semaforo testar-erros).
#   4. Teste de concorrência (processos + threads em /dev e /proc enquanto
#      o timer troca os sinais).
#   5. rmmod com descritor aberto deve ser recusado (módulo em uso).
#   6. Varredura do dmesg por BUG/WARNING/Oops e kmemleak (se disponível).
#
# Uso: sudo ./scripts/testes.sh [ciclos_insmod] [processos] [threads] [segundos]
set -uo pipefail

MODULE_NAME="semaforo_driver"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"
KO_PATH="$REPO_ROOT/kernel/${MODULE_NAME}.ko"
CLI="$REPO_ROOT/user/cli_semaforo"
CONC="$REPO_ROOT/user/teste_concorrencia"
DEV_PATH="/dev/semaforo"
PROC_PATH="/proc/semaforo"
SYS_CLASS="/sys/class/semaforo_class"

CICLOS="${1:-10}"
PROCS="${2:-4}"
THREADS="${3:-8}"
SEGUNDOS="${4:-6}"

PASS=0
FAIL=0

ok()   { PASS=$((PASS + 1)); echo "  [ OK ] $*"; }
nok()  { FAIL=$((FAIL + 1)); echo "  [FAIL] $*"; }
check() { local desc="$1"; shift; if "$@" >/dev/null 2>&1; then ok "$desc"; else nok "$desc"; fi; }
secao() { echo; echo "== $* =="; }

modulo_carregado() { grep -q "^${MODULE_NAME} " /proc/modules; }
chrdev_registrado() { grep -qw "semaforo" /proc/devices; }

carregar() {
    insmod "$KO_PATH" && chmod 666 "$DEV_PATH"
}

if [[ $EUID -ne 0 ]]; then
    echo "Erro: execute como root (ex.: sudo $0)." >&2
    exit 1
fi

for f in "$KO_PATH" "$CLI" "$CONC"; do
    if [[ ! -x "$f" && ! -f "$f" ]]; then
        echo "Erro: '$f' não encontrado. Rode 'make all' na raiz do repositório." >&2
        exit 1
    fi
done

if modulo_carregado; then
    echo "Módulo já carregado; removendo antes dos testes..."
    rmmod "$MODULE_NAME" || exit 1
fi

# Marcador no log do kernel: só as mensagens após ele são analisadas.
MARCADOR="semaforo-testes: inicio $$ $(date +%s)"
echo "$MARCADOR" > /dev/kmsg

# Mensagens do kernel desde o marcador (se o buffer circular o descartou, usa tudo).
dmesg_desde_marcador() {
    dmesg | awk -v m="$MARCADOR" 'achou {print} index($0, m) {achou=1} END {if (!achou) exit 1}' \
        || dmesg
}

secao "1. Ciclos de insmod/rmmod ($CICLOS vezes)"
falhou_ciclo=0
for ((i = 1; i <= CICLOS; i++)); do
    if ! carregar; then falhou_ciclo=1; echo "  insmod falhou no ciclo $i"; break; fi
    [[ -c "$DEV_PATH" && -e "$PROC_PATH" && -d "$SYS_CLASS" ]] || { falhou_ciclo=1; echo "  interfaces ausentes no ciclo $i"; }
    chrdev_registrado || { falhou_ciclo=1; echo "  chrdev ausente em /proc/devices no ciclo $i"; }
    # uso rápido entre carga e descarga
    "$CLI" iniciar >/dev/null && "$CLI" info >/dev/null && cat "$PROC_PATH" >/dev/null || falhou_ciclo=1
    if ! rmmod "$MODULE_NAME"; then falhou_ciclo=1; echo "  rmmod falhou no ciclo $i"; break; fi
    [[ ! -e "$DEV_PATH" && ! -e "$PROC_PATH" && ! -e "$SYS_CLASS" ]] || { falhou_ciclo=1; echo "  recursos remanescentes no ciclo $i"; }
    chrdev_registrado && { falhou_ciclo=1; echo "  chrdev não liberado no ciclo $i"; }
done
if ((falhou_ciclo == 0)); then ok "$CICLOS ciclos sem falhas e sem recursos remanescentes"; else nok "ciclos de insmod/rmmod"; fi

carregar || { echo "insmod falhou"; exit 1; }

secao "2. Testes funcionais"
check "leitura textual via /dev (read)"            "$CLI" status
check "leitura textual via /proc"                  cat "$PROC_PATH"
check "ioctl GET_STATUS"                           "$CLI" info
check "ioctl SET_DURACOES 2 1 2"                   "$CLI" duracoes 2 1 2
check "ioctl CONTROLE iniciar"                     "$CLI" iniciar
sleep 3
transicoes=$("$CLI" info | awk -F'[: ]+' '/^Transicoes/ {print $2}')
if [[ "${transicoes:-0}" -ge 1 ]]; then ok "timer trocou de sinal ($transicoes transições em 3 s)"; else nok "timer não trocou de sinal"; fi
check "ioctl CONTROLE pausar"                      "$CLI" pausar
check "ioctl CONTROLE reiniciar"                   "$CLI" reiniciar
check "write textual via /dev (green=4)"           "$CLI" enviar "green=4"
check "write textual via /proc (red=6)"            bash -c "echo red=6 > $PROC_PATH"
grep -q "verde=4, amarelo=1, vermelho=6" "$PROC_PATH" && ok "durações refletidas em /proc" || nok "durações não refletidas em /proc"
check "ioctl ZERAR_STATS"                          "$CLI" zerar
check "write textual 'reset'"                      "$CLI" enviar reset

secao "3. Testes de erro e estados-limite"
if "$CLI" testar-erros; then ok "cli_semaforo testar-erros"; else nok "cli_semaforo testar-erros"; fi
if echo "invalido" > "$PROC_PATH" 2>/dev/null; then nok "/proc aceitou comando inválido"; else ok "/proc rejeita comando inválido"; fi

secao "4. Concorrência ($PROCS processos x $THREADS threads durante $SEGUNDOS s)"
if "$CONC" "$PROCS" "$THREADS" "$SEGUNDOS"; then ok "teste_concorrencia"; else nok "teste_concorrencia"; fi

# Leitores de shell concorrentes em /proc e /dev + comandos via cliente.
pids=()
for ((j = 0; j < 4; j++)); do
    ( for ((k = 0; k < 200; k++)); do cat "$PROC_PATH" "$DEV_PATH" >/dev/null || exit 1; done ) & pids+=($!)
    ( for ((k = 0; k < 100; k++)); do "$CLI" reiniciar >/dev/null && "$CLI" pausar >/dev/null || exit 1; done ) & pids+=($!)
done
conc_ok=1
for p in "${pids[@]}"; do wait "$p" || conc_ok=0; done
if ((conc_ok)); then ok "leitores/escritores de shell concorrentes"; else nok "leitores/escritores de shell concorrentes"; fi

secao "5. Remoção com dispositivo em uso"
exec {fd}<"$DEV_PATH"
if rmmod "$MODULE_NAME" 2>/dev/null; then nok "rmmod deveria falhar com /dev/semaforo aberto"; carregar; else ok "rmmod recusado com descritor aberto"; fi
exec {fd}<&-

secao "6. Descarga final e verificação do kernel"
check "rmmod final" rmmod "$MODULE_NAME"
[[ ! -e "$DEV_PATH" && ! -e "$PROC_PATH" && ! -e "$SYS_CLASS" ]] && ! chrdev_registrado \
    && ok "todos os recursos liberados (/dev, /proc, /sys/class, chrdev)" \
    || nok "recursos remanescentes após rmmod"

NOVAS=$(dmesg_desde_marcador)
if grep -Eiq "BUG:|WARNING:|Oops|general protection|refcount_t|use-after-free|INFO: task .* blocked" <<<"$NOVAS"; then
    nok "dmesg contém mensagens de erro do kernel:"
    grep -Ei "BUG:|WARNING:|Oops|general protection|refcount_t|use-after-free|blocked" <<<"$NOVAS" | head -n 20
else
    ok "dmesg sem BUG/WARNING/Oops ($(grep -c semaforo <<<"$NOVAS") linhas do módulo)"
fi

KMEMLEAK=/sys/kernel/debug/kmemleak
if [[ -w "$KMEMLEAK" ]]; then
    echo scan > "$KMEMLEAK"; sleep 5; echo scan > "$KMEMLEAK"
    if grep -q "$MODULE_NAME" "$KMEMLEAK"; then nok "kmemleak reportou vazamentos do módulo"; else ok "kmemleak sem vazamentos do módulo"; fi
else
    echo "  [INFO] kmemleak indisponível neste kernel (CONFIG_DEBUG_KMEMLEAK); verificação pulada"
fi

echo
echo "Resumo: $PASS ok, $FAIL falha(s)"
echo "Últimas mensagens do módulo no dmesg:"
grep -i semaforo <<<"$NOVAS" | tail -n 8
((FAIL == 0))
