FROM python:3.10-slim
WORKDIR /app
COPY . /app/online
RUN mkdir -p /data
EXPOSE 8765/tcp
EXPOSE 13950/udp
CMD ["python", "-m", "online.server", "--host", "0.0.0.0", "--port", "8765", "--udp-relay-port", "13950", "--db", "/data/gt3_online.db"]
