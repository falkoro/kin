# Kin's server: the same kin program built without the window, so it needs
# qt6-base alone. Kin is built against Arch's Qt, so the image is Arch too.
FROM docker.io/library/archlinux:latest AS build
RUN pacman -Syu --noconfirm --needed base-devel cmake qt6-base
WORKDIR /src
COPY CMakeLists.txt LICENSE ./
COPY src ./src
COPY share ./share
RUN cmake -S . -B build -DKIN_WINDOW=OFF -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build --target kin -j"$(nproc)" \
    && strip build/kin

FROM docker.io/library/archlinux:latest
RUN pacman -Syu --noconfirm --needed qt6-base tzdata \
    && pacman -Scc --noconfirm \
    && rm -rf /var/cache/pacman/pkg/* /var/lib/pacman/sync/* /usr/share/man/* /usr/share/doc/* /usr/share/info/*
COPY --from=build /src/build/kin /usr/local/bin/kin
# The server runs as the data folder's owner, who has no home in the image;
# HOME only has to be somewhere it can write its lock files.
ENV KIN_DATA=/data KIN_HOST=server HOME=/tmp
EXPOSE 7350
ENTRYPOINT ["kin"]
CMD ["serve", "--bind", "0.0.0.0"]
