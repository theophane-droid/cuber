#!/bin/bash
docker build . -t libffi-win
docker run --rm -it -v $(pwd)/output:/output libffi-win

