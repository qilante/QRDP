#!/usr/bin/env bash
#
# Generates a self-signed certificate/key pair for QilanteRDP.
# QilanteRDP never falls back to an unencrypted or unauthenticated session,
# so a certificate is always required.
#
set -euo pipefail

out_dir="${1:-.}"
cn="${2:-qilanterdp}"

san="DNS:localhost,IP:127.0.0.1"
if [[ -n ${3:-} ]]; then
  if [[ ! $3 =~ ^[0-9a-fA-F:.]+$ ]]; then
    echo "Expected a LAN IP address as the third argument" >&2
    exit 1
  fi
  san+=",IP:$3"
fi

umask 077
mkdir -p "${out_dir}"

cert="${out_dir}/server.crt"
key="${out_dir}/server.key"

openssl req -x509 -newkey rsa:3072 -sha256 -nodes \
  -keyout "${key}" \
  -out "${cert}" \
  -days 825 \
  -subj "/CN=${cn}" \
  -addext "subjectAltName=${san}"

chmod 600 "${key}"

echo "certificate: ${cert}"
echo "private key: ${key}"
