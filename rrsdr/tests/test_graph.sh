#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT HUP INT TERM
cc -std=gnu11 -O2 -Wall -Wextra -Irrsdr \
   rrsdr/tests/graph.c rrsdr/graph.c rrsdr/owner.c rrsdr/slice.c \
   -lliquid -lm -lpthread -o "$work/sdr-graph"
"$work/sdr-graph"
