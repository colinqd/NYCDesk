# native/linux_media 的可复现构建/测试环境（W3.1）
#
# 为什么要有这个镜像：linux_media 之前是「谁能临时开一台带 X11 头的 Linux 机器，谁验一次」，
# 本机（Windows）根本没有这些头，于是整个目录被一句 BLOCKED 盖住，连已经能跑的 socket
# 套件也进不了 CI。镜像把依赖固定下来，让「能不能编」不再取决于谁手上有哪台机器。
#
# 为什么钉 22.04 而不是 ubuntu:latest：NYCD-33 那次 -Werror 全绿的事实是在 WSL 22.04
# （gcc 11.4）上取得的；镜像与它对齐，本地与 CI 才是同一套编译器/头文件版本，
# 否则「本地绿、CI 红」会被误读成代码问题。
#
# 用法（一条命令建起来并跑 ctest）：
#   docker build -t nycdesk-linux-media native/linux_media/container
#   docker run --rm -v "$PWD":/src nycdesk-linux-media
#
# 镜像里装了什么、对应哪个开关：
#   build-essential cmake ninja-build pkg-config  -> transport 级 + capture 级的构建工具
#   libssl-dev                                    -> tls 级（OpenSSL；capture 级链接它）
#   libx11-dev libxext-dev libxtst-dev            -> capture 级（Xlib / XShm / XTest）
#   libxrandr-dev                                 -> capture 级（RandR 屏表：display_enum.cpp）
#   libva-dev                                     -> capture 级（VA-API 能力探测，含 libva-drm）
#   libopenh264-dev                               -> capture 级（软件 H.264 编码器，W3.4）
#                                                    注意：BSD 许可；不用 x264（GPL），理由见
#                                                    native/linux_media/encoder_openh264.hpp
#   xvfb x11-utils                                -> x11_display / x11_capture 套件的虚拟屏 + xdpyinfo
# 只建 transport 级时这些包一个都不需要；只建 tls 级时只需要 libssl-dev 与构建工具，
# 见 .github/workflows/ci.yml 的 transport / tls 两条 job。

FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
ENV LC_ALL=C.UTF-8

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      build-essential \
      cmake \
      ninja-build \
      pkg-config \
      libssl-dev \
      libx11-dev \
      libxext-dev \
      libxrandr-dev \
      libxtst-dev \
      libva-dev \
      xvfb \
      x11-utils \
 && rm -rf /var/lib/apt/lists/*

COPY run-ci.sh /usr/local/bin/run-ci.sh
RUN chmod +x /usr/local/bin/run-ci.sh

# 源码从 bind mount 进来：镜像里不烤仓库副本，跑的一定是当前工作树。
WORKDIR /src
ENTRYPOINT ["/usr/local/bin/run-ci.sh"]
