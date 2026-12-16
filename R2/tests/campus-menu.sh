#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source env.sh
work=$(mktemp -d "$PWD/out/campus-menu.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
ROOT=$PWD

run_case() {
    label=$1
    main_rel=$2
    build_script=$3
    executable=$4
    is_simple=$5
    dir="$work/$label"
    mkdir -p "$dir"
    cp -R SimpleMTKClient "$dir/"
    for entry in src tests menu firmware; do
        ln -s "$ROOT/$entry" "$dir/$entry"
    done
    cp build-simplemtk.sh build-user.sh run.sh env.sh check.sh "$dir/"

    target="$dir/$main_rel"
    transformed="$dir/transformed.swift"
    {
        printf 'let isSimpleClient = %s\n' "$is_simple"
        head -1 "$ROOT/tests/campus-menu.swift"
    } > "$transformed"
    awk '
        /^app.delegate = delegate/ {exit}
        /let defaults = UserDefaults.standard/ {
            sub(/UserDefaults.standard/,"UserDefaults(suiteName:testDomain)!")
            print; next
        }
        /savedSSIDsCache = WiFiKeychain.savedSSIDs\(\)/ {
            sub(/WiFiKeychain.savedSSIDs\(\)/,"[]")
            print; next
        }
        /task.standardOutput = pipe/ {
            print "        mockProbe(task)"
            print
            next
        }
        /if NSWorkspace.shared.open\(CampusPortal.login\)/ {
            sub(/if NSWorkspace.shared.open\(CampusPortal.login\)/,"if mockBrowser()")
            print; next
        }
        {print}
    ' "$target" >> "$transformed"
    tail -n +2 "$ROOT/tests/campus-menu.swift" >> "$transformed"
    mv "$transformed" "$target"

    echo "== $label =="
    if ! (cd "$dir" && bash "$build_script" > "$dir/build.log" 2>&1); then
        cat "$dir/build.log"
        exit 1
    fi
    "$dir/$executable"
}

run_case SimpleMTK SimpleMTKClient/SimpleMTK/R2Bridge/main.swift build-simplemtk.sh out/SimpleMTK.app/Contents/MacOS/SimpleMTK true
