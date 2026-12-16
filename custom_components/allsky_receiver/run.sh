#!/usr/bin/env bash
set -e

PORT=$(jq -r '.port // 8090' /data/options.json)
BASE_DIR=$(jq -r '.base_dir // "/config/allsky"' /data/options.json)
MQTT_HOST=$(jq -r '.mqtt_host // "core-mosquitto"' /data/options.json)
MQTT_PORT=$(jq -r '.mqtt_port // 1883' /data/options.json)
MQTT_USER=$(jq -r '.mqtt_user // ""' /data/options.json)
MQTT_PASS=$(jq -r '.mqtt_pass // ""' /data/options.json)
MQTT_TOPIC=$(jq -r '.mqtt_topic // "allsky/preview"' /data/options.json)

echo "Starting Allsky Receiver on port ${PORT} -> ${BASE_DIR}"
exec /app/allsky_server \
  "${PORT}" \
  "${BASE_DIR}" \
  "${MQTT_HOST}" \
  "${MQTT_PORT}" \
  "${MQTT_USER}" \
  "${MQTT_PASS}" \
  "${MQTT_TOPIC}"