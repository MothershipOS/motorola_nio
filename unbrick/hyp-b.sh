#!/usr/bin/env bash
# The nio's hyp partitions over EDL (generic `mship-dev edl`, this phone's layout): hyp_a = LUN3, hyp_b = LUN5, both
# sectors 1184..3231 (2048 x 4 KiB). The phone in EDL (05c6:9008), the Firehose programmer as $LOADER.
#
#   unbrick/hyp-b.sh probe                      read only: hyp_a / hyp_b digests against the stock hyp
#   unbrick/hyp-b.sh restore <stock hyp_b.img>  dry run: what it would write
#   unbrick/hyp-b.sh restore <img> --commit     the stock hyp back into hyp_b (refuses any other image)
#   unbrick/hyp-b.sh flash <padded mbn> --commit  any image into hyp_b (u-boot: boot/u-boot-hyp.padded.img)
set -euo pipefail
: "${LOADER:?set LOADER to the Firehose programmer (prog_firehose_ddr_SM8250.elf)}"
STOCK=f69538bf3fded342bb1679c3d01f0b2ad4ba930b235c11fda210efcf0240d8b2
# paths are taken from the caller's directory; resolve them before the cd into the mothershipOS root (three up)
self=$(realpath "$0")
LOADER=$(realpath "$LOADER")
img=${2:+$(realpath "$2")}
cd "$(dirname "$self")/../../.."
edl() { cargo run -q -p mship-dev -- edl --loader "$LOADER" "$@"; }
case "${1:-}" in
  probe)
    for p in "hyp_a 3" "hyp_b 5"; do set -- $p
      d=$(edl --digest "$2" 1184 2048 | sed -n 's/^digest: //p')
      echo "$1 (LUN$2 1184+2048): $d $([ "$d" = $STOCK ] && echo '== stock' || echo '!= stock')"
    done ;;
  restore) edl --program 5 1184 2048 "$img" --expect $STOCK ${3:-} ;;
  flash) edl --program 5 1184 2048 "$img" ${3:-} ;;
  *) sed -n '2,9p' "$self"; exit 1 ;;
esac
