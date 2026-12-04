# Owned, disposable test fixture. No credentials or user databases are embedded.
# The community source documents --disable-license for its open source build.
# stdbool.h avoids mixed legacy char/bool declarations with modern toolchain headers.
FROM ubuntu:22.04 AS dependencies
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends git gcc g++ make bison flex perl libreadline-dev zlib1g-dev libssl-dev libossp-uuid-dev libxml2-dev libxslt1-dev libicu-dev libpam0g-dev libcurl4-openssl-dev libevent-dev libyaml-dev liblz4-dev libzstd-dev libssh2-1-dev ca-certificates && rm -rf /var/lib/apt/lists/*
FROM dependencies AS build
ARG OPENTENBASE_REF=b2b129b35b58855ea0017650ab2abce192a4d93c
RUN git init /opt/src && cd /opt/src && git remote add origin https://github.com/OpenTenBase/OpenTenBase.git && git fetch --depth 1 origin "$OPENTENBASE_REF" && git checkout --detach FETCH_HEAD
WORKDIR /opt/src
RUN ln -s /usr/lib/$(gcc -print-multiarch)/libzstd.a /usr/local/lib/libzstd.a && ln -s /usr/lib/$(gcc -print-multiarch)/liblz4.a /usr/local/lib/liblz4.a
RUN ./configure --prefix=/opt/ndg-opentenbase --enable-user-switch --disable-license --with-libxml --with-openssl --with-ossp-uuid CFLAGS="-O2 -include stdbool.h" > /opt/configure.log 2>&1 || (tail -40 /opt/configure.log; tail -90 config.log; exit 1)
RUN make -j6 > /opt/build.log 2>&1 || (grep -n -E 'error:|fatal|No rule|Error' /opt/build.log | head -20; tail -10 /opt/build.log; exit 1)
RUN make install > /opt/install.log 2>&1 || (tail -40 /opt/install.log; exit 1)
RUN useradd -m -s /bin/bash ndg && mkdir /home/ndg/data && chown -R ndg:ndg /home/ndg
ENV PATH=/opt/ndg-opentenbase/bin:$PATH LD_LIBRARY_PATH=/opt/ndg-opentenbase/lib
USER ndg
CMD ["sleep","infinity"]
