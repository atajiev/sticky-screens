#!/usr/bin/env bash
# Находит (или создаёт) KV-пространство STICKY и адрес воркера.
# Пишет KV_ID и API_URL в $GITHUB_ENV. Требует CLOUDFLARE_API_TOKEN и CLOUDFLARE_ACCOUNT_ID.
set -euo pipefail
API="https://api.cloudflare.com/client/v4/accounts/${CLOUDFLARE_ACCOUNT_ID}"
AUTH="Authorization: Bearer ${CLOUDFLARE_API_TOKEN}"

KV_ID=$(curl -fsS -H "$AUTH" "$API/storage/kv/namespaces?per_page=100" | jq -r '.result[] | select(.title=="STICKY") | .id' | head -1)
if [ -z "$KV_ID" ]; then
  KV_ID=$(curl -fsS -X POST -H "$AUTH" -H "Content-Type: application/json" \
    --data '{"title":"STICKY"}' "$API/storage/kv/namespaces" | jq -r '.result.id')
fi
SUB=$(curl -fsS -H "$AUTH" "$API/workers/subdomain" | jq -r '.result.subdomain // empty')
echo "KV_ID=$KV_ID" >> "$GITHUB_ENV"
if [ -n "$SUB" ]; then
  echo "API_URL=https://sticky-api.${SUB}.workers.dev" >> "$GITHUB_ENV"
  echo "Worker: https://sticky-api.${SUB}.workers.dev"
else
  echo "workers.dev subdomain not set"
fi
