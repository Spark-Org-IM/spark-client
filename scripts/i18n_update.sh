#!/usr/bin/env bash
# Regenerate po/spark-client.pot and merge it into every existing .po file.
# Requires python3 and gettext (msgmerge); Weblate normally does the merge for
# deployed translations, but this keeps local work comfortable.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

python3 scripts/i18n_extract.py --write-pot
for po in po/*.po; do
  [ -e "$po" ] || continue
  msgmerge --quiet --update --backup=none "$po" po/spark-client.pot
done
