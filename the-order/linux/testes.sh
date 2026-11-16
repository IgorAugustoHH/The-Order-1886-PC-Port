#!/usr/bin/env bash
# The Linux counterpart of the .bat files: one test = a name, its variables and a note.
# bash testes.sh <TESTE>       runs it in this terminal (log on screen and in work/runN.log)
# bash testes.sh --atalhos     (re)creates one Desktop icon per test; each opens a log window
# To add a test: one line in the list below.
set -u
AQUI="$(cd "$(dirname "$0")" && pwd)"

# NAME | variables | what it is for
TESTES='
JOGAR_THE_ORDER|BB_FPS_LIMIT=60|Jogo normal, 60 FPS (F9 alterna 30/60/90/120)
JOGAR_30FPS|BB_FPS_LIMIT=30|Jogo a 30 FPS, como no PS4
TESTE_16BITS_LIGADO|BB_U16_OFFSETS=1 BB_JANELA=1|AMD: buffers de 2 bytes lidos por palavra (correção nova)
TESTE_16BITS_DESLIGADO|BB_U16_OFFSETS=0 BB_JANELA=1|AMD: como antes, sem a correção de 16 bits (controle)
TESTE_RASTRO_PIPELINES|BB_TRACE_PIPELINES=1 BB_JANELA=1|Mostra no log cada shader de compute antes de criar (achar o que derruba o driver)
TESTE_SUBGRUPO_DRIVER|BB_SUBGROUP64=0 BB_JANELA=1|AMD: sem forçar subgrupo de 64 nos shaders de compute (sem rastro)
TESTE_WHITECHAPEL_TRAVA|BB_TRACE_PIPELINES=1 RADV_DEBUG=hang BB_JANELA=1|Queda da GPU (Whitechapel): o driver AMD salva o shader que travou em ~/radv_dumps_* (mais lento)
TESTE_WHITECHAPEL_VALIDACAO|BB_VALIDACAO=1 BB_TRACE_PIPELINES=1 BB_JANELA=1|Camada de validação Vulkan: aponta o shader/binding que não bate com o pipeline (bem mais lento; erros em work/validacao.txt)
TESTE_COMPUTE_SEM_THREADS|BB_TOGGLES=576460752303439872 BB_JANELA=1|Shaders de compute criados na hora, sem threads de fundo (toggle AsyncCompute + o padrão 16384)
'

if [ "${1:-}" = --atalhos ]; then
    DESK="$HOME/Desktop"; mkdir -p "$DESK"
    rm -f "$DESK"/TO_*.desktop
    while IFS='|' read -r nome vars nota; do
        [ -z "$nome" ] && continue
        f="$DESK/TO_$nome.desktop"
        cat > "$f" <<EOF
[Desktop Entry]
Type=Application
Name=TO $nome
Comment=$nota
Exec=gnome-terminal --title="The Order: $nome" --geometry=160x45 -- bash "$AQUI/testes.sh" $nome
Icon=utilities-terminal
Terminal=false
EOF
        chmod +x "$f"
        gio set "$f" metadata::trusted true 2>/dev/null
        echo "atalho: $f"
    done <<< "$TESTES"
    # TOport: the release's launcher window (toport.sh).
    f="$DESK/TO_TOPORT.desktop"
    cat > "$f" <<EOF
[Desktop Entry]
Type=Application
Name=TOport
Comment=The Order: 1886 - TOport (o mesmo launcher do Windows)
Exec=bash "$AQUI/toport.sh"
Icon=$AQUI/../../launcher/toport_256.png
Terminal=false
EOF
    chmod +x "$f"; gio set "$f" metadata::trusted true 2>/dev/null
    echo "atalho: $f"
    # Closing the game without Alt+F4 (Moonlight would take it): this icon, or Ctrl+Alt+K
    # (a Cinnamon custom shortcut, set below).
    f="$DESK/TO_FECHAR_JOGO.desktop"
    cat > "$f" <<EOF
[Desktop Entry]
Type=Application
Name=TO FECHAR_JOGO
Comment=Fecha o The Order (bb-probe) sem fechar o Moonlight. Atalho: Ctrl+Alt+K
Exec=pkill -x bb-probe
Icon=process-stop
Terminal=false
EOF
    chmod +x "$f"; gio set "$f" metadata::trusted true 2>/dev/null
    K=/org/cinnamon/desktop/keybindings/custom-keybindings/fechar-jogo
    dconf write $K/name "'Fechar The Order'"
    dconf write $K/command "'pkill -x bb-probe'"
    dconf write $K/binding "['<Primary><Alt>k']"
    L=$(gsettings get org.cinnamon.desktop.keybindings custom-list)
    case "$L" in
    *fechar-jogo*) ;;
    "@as []"|"[]") gsettings set org.cinnamon.desktop.keybindings custom-list "['fechar-jogo']" ;;
    *) gsettings set org.cinnamon.desktop.keybindings custom-list "${L%]}, 'fechar-jogo']" ;;
    esac
    echo "atalho: $f (e Ctrl+Alt+K)"
    exit 0
fi

LINHA=$(grep -E "^${1:-}\|" <<< "$TESTES")
if [ -z "${1:-}" ] || [ -z "$LINHA" ]; then
    echo "Testes disponíveis:"; grep -E '\|' <<< "$TESTES" | awk -F'|' '{printf "  %-24s %s\n", $1, $3}'
    exit 1
fi
IFS='|' read -r nome vars nota <<< "$LINHA"
echo "################################################################"
echo "# $nome"
echo "# $nota"
echo "# Variáveis: $vars"
echo "################################################################"
# shellcheck disable=SC2086
env BB_TESTE="$nome" $vars bash "$AQUI/../iterar-linux.sh" "${2:-0}"
echo
echo "Fim do teste $nome. Log completo em ~/projetos/the-order-1886/work/ (o run mais novo)."
read -r -p "Enter para fechar esta janela..." _
