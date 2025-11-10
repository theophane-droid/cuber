FROM debian:stable-slim

# Dépendances minimales
RUN apt-get update && apt-get install -y \
    git autoconf automake libtool make gcc \
    mingw-w64 pkg-config texinfo && \
    rm -rf /var/lib/apt/lists/*

#RUN apt -y install textinfo
# Répertoire de travail
WORKDIR /build

# Clone du repo officiel libffi
RUN git clone https://github.com/libffi/libffi.git && cd libffi && ./autogen.sh

RUN cd libffi && \
    mkdir build-win64 && cd build-win64 && \
    ../configure \
      --host=x86_64-w64-mingw32 \
      --build=x86_64-linux-gnu \
      --disable-shared \
      --enable-static \
      --prefix=/output && \
    make -j$(nproc) && \
    make install

# L’archive sera dans /output/lib/libffi.a
CMD ["bash"]

