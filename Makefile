# Docs conveniences. The BUILD system is CMake (see docs/build_and_linking.md):
#   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j

.PHONY: docs docs-sync docs-serve

docs-sync:
	./tools/sync_docs.sh

docs: docs-sync
	hugo -s site -d public

docs-serve: docs-sync
	hugo server -s site -D
