FROM scratch
COPY --chmod=755 rootfs/ /
WORKDIR /data
USER 65532:65532
ENTRYPOINT ["/bin/telegram-relay","/etc/relay.json","0.0.0.0","8080"]
