FROM debian:13-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends     build-essential cmake ninja-build && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt LICENSE NOTICE ./
COPY apps/sql/ apps/sql/
COPY include/quesail/sql/ include/quesail/sql/
COPY src/sql/ src/sql/
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release     -DQUESAIL_COMPILER_ONLY=ON -DBUILD_TESTING=OFF     "-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++ -static-libgcc" &&     cmake --build /build --parallel 4 --target quesail-sql &&     /build/bin/quesail-sql --help

FROM debian:13-slim
LABEL org.opencontainers.image.source="https://github.com/duhbbx/Quesail"       org.opencontainers.image.description="Quesail command-line SQL parser, formatter and optimizer"       org.opencontainers.image.licenses="Apache-2.0"
COPY --from=build /build/bin/quesail-sql /usr/local/bin/quesail-sql
COPY LICENSE NOTICE /usr/share/doc/quesail/
WORKDIR /work
USER 65532:65532
ENTRYPOINT ["/usr/local/bin/quesail-sql"]
CMD ["--help"]
