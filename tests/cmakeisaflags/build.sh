#!/bin/sh
set -eu
cd "$(dirname "$0")"
cmake -P check.cmake
