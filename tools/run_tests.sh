#!/usr/bin/env bash
# Pruebas que GitHub ejecuta en cada compilación (también valen en el Mac).
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)

echo "== Empaquetador idéntico al oficial"
if [ -f build/app.bin ] && command -v pwsh >/dev/null; then
    pwsh -NoProfile -File tools/check_packager.ps1
else
    echo "(se salta: no hay build/app.bin o pwsh)"
fi

echo "== Pruebas del motor"
cc -O2 -Wall -Wextra -std=c99 -o "$out/test" host/test_engine.c core/rt8_engine.c
"$out/test"

echo "== Demo en WAV"
cc -O2 -Wall -Wextra -std=c99 -o "$out/demo" host/demo.c core/rt8_engine.c
"$out/demo" samples "$out/demo.wav"

echo "== Simulador de la interfaz (incluye guardar y recuperar)"
cc -O1 -Wall -Wextra -std=c99 -Ihost/sim/inc -Icore -Ifirmware/app/rt8 -o "$out/sim" \
   host/sim/sim.c firmware/app/rt8/rt8_ui.c firmware/app/rt8/rt8_kit.c core/rt8_engine.c
(cd "$out" && ./sim)
echo "Todo OK"
