#!/usr/bin/with-contenv bashio
# HA add-on entrypoint: render options -> /data/config.json, then run the shim.
# The DB lives on the add-on's persistent /data volume. HA is reached through the
# Supervisor proxy (http://supervisor/core) with the injected $SUPERVISOR_TOKEN.
set -e
CONFIG=/data/config.json

bashio::log.info "Rendering hatch-shim config"
cat > "${CONFIG}" <<EOF
{
  "listen_host": "0.0.0.0",
  "listen_port": 8080,
  "db_path": "/data/hatch_shim.db",
  "tz": "$(bashio::config 'tz')",
  "accept_any_login": $(bashio::config 'accept_any_login'),
  "member": {
    "id": $(bashio::config 'member_id'),
    "email": "local@hatch",
    "firstName": "$(bashio::config 'parent_name')",
    "lastName": "",
    "timezone": "$(bashio::config 'tz')",
    "defaultUnitOfMeasure": "KG",
    "active": true
  },
  "baby": {
    "id": $(bashio::config 'baby_id'),
    "name": "$(bashio::config 'baby_name')",
    "gender": "Unknown",
    "birthDate": "$(bashio::config 'baby_birthdate')",
    "dueDate": "$(bashio::config 'baby_birthdate')",
    "birthWeight": 3200.0,
    "birthLength": 50.0
  },
  "ha_url": "http://supervisor/core",
  "ha_token": "${SUPERVISOR_TOKEN}",
  "mirror_to_ha": $(bashio::config 'mirror_to_ha'),
  "poll_ha_weight": $(bashio::config 'poll_ha_weight'),
  "ha_weight_entity": "$(bashio::config 'ha_weight_entity')"
}
EOF

bashio::log.info "Starting hatch-shim on :8080 (point the patched APK here)"
exec python3 /app/hatch_shim.py --config "${CONFIG}"
