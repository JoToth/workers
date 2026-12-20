#!/usr/bin/env bash
# Test/demo only. Never use these identities or keys in a real deployment.
set -euo pipefail
umask 077
[[ $# == 1 && "$1" = /* && ! -e "$1" && ! -L "$1" ]] || { echo 'Usage: provision_demo_credentials.sh NEW_ABSOLUTE_DIRECTORY' >&2; exit 2; }
out="$1"
mkdir -m 700 -- "$out"
issuer="$(mktemp -d)"
trap 'rm -rf -- "$issuer"' EXIT
cd "$issuer"
mkdir newcerts
: > index.txt
printf '1000\n' > serial
printf '1000\n' > crlnumber
cat > ca.cnf <<'CONF'
[ca]
default_ca = issuer
[issuer]
database = index.txt
new_certs_dir = newcerts
certificate = ca.pem
private_key = ca.key.pem
serial = serial
crlnumber = crlnumber
default_md = sha256
default_days = 7
default_crl_days = 7
policy = naming
unique_subject = no
[naming]
commonName = supplied
[client]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature
extendedKeyUsage = clientAuth
subjectAltName = DNS:client.example.test
[server]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature
extendedKeyUsage = serverAuth
subjectAltName = DNS:server.example.test
CONF
openssl req -new -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -noenc \
  -subj '/CN=Workers temporary smoke issuer' -days 7 -keyout ca.key.pem -out ca.pem \
  -addext 'basicConstraints=critical,CA:TRUE' -addext 'keyUsage=critical,keyCertSign,cRLSign' \
  -addext 'subjectKeyIdentifier=hash'
for role in client server revoked; do
  extension="$role"; [[ "$role" != revoked ]] || extension=client
  openssl req -new -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -noenc \
    -subj "/CN=Workers demo $role" -keyout "$out/$role.key.pem" -out "$role.csr"
  openssl ca -batch -notext -config ca.cnf -extensions "$extension" -in "$role.csr" -out "$out/$role.pem"
done
openssl ca -batch -config ca.cnf -revoke "$out/revoked.pem"
openssl ca -batch -config ca.cnf -gencrl -out "$out/ca.crl.pem"
cp ca.pem "$out/ca.pem"
chmod 600 "$out"/*.key.pem
openssl verify -CAfile "$out/ca.pem" -CRLfile "$out/ca.crl.pem" -crl_check -purpose sslclient "$out/client.pem"
openssl verify -CAfile "$out/ca.pem" -CRLfile "$out/ca.crl.pem" -crl_check -purpose sslserver "$out/server.pem"
printf 'Fresh demo credentials provisioned (7-day lifetime, issuer private key not retained).\n'
