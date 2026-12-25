#!/bin/sh
set -eu

cd "$(dirname "$0")/../.."
archive=build/harbor/boost_1_90_0.tar.bz2
mkdir -p build/harbor

if [ ! -f "$archive" ]; then
    curl -fLsS --retry 3 https://archives.boost.io/release/1.90.0/source/boost_1_90_0.tar.bz2 -o "$archive.part"
    mv "$archive.part" "$archive"
fi

docker build -f benchmarks/harbor/Dockerfile \
    --build-arg "JOBS=${JOBS:-4}" \
    --output type=local,dest=build/harbor/dist .
