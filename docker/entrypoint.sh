#!/bin/sh
set -eu

if [ "$#" -eq 0 ]; then
    set -- --config /etc/vesta/vestad.conf
    if [ ! -f /var/lib/vesta/MANIFEST ]; then
        vestad --init "$@"
    fi
fi

exec vestad "$@"
