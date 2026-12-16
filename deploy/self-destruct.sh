#!/usr/bin/env bash
# Runs on the Azure VM (as root): schedule deletion of the VM's own resource group at $WHEN (UTC),
# so a student-credit deployment can't run forever. Uses the VM's managed identity, which
# deploy/azure.sh scopes to that one resource group. Cancel with:
#   sudo systemctl disable --now ttybuffs-self-destruct.timer
set -euo pipefail
: "${WHEN:?set WHEN='YYYY-MM-DD HH:MM:SS' (UTC)}"

cat > /usr/local/bin/ttybuffs-self-destruct <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
imds=http://169.254.169.254/metadata
token=$(curl -fsS -H Metadata:true "$imds/identity/oauth2/token?api-version=2018-02-01&resource=https://management.azure.com/" |
        python3 -c 'import json,sys; print(json.load(sys.stdin)["access_token"])')
read -r sub rg < <(curl -fsS -H Metadata:true "$imds/instance/compute?api-version=2021-02-01" |
        python3 -c 'import json,sys; d=json.load(sys.stdin); print(d["subscriptionId"], d["resourceGroupName"])')
echo "deleting resource group $rg"
curl -fsS -X DELETE -H "Authorization: Bearer $token" \
    "https://management.azure.com/subscriptions/$sub/resourcegroups/$rg?api-version=2021-04-01"
EOF
chmod 755 /usr/local/bin/ttybuffs-self-destruct

cat > /etc/systemd/system/ttybuffs-self-destruct.service <<'EOF'
[Unit]
Description=Delete this VM's Azure resource group (ttybuffs expiry)
Wants=network-online.target
After=network-online.target

[Service]
Type=oneshot
ExecStart=/usr/local/bin/ttybuffs-self-destruct
EOF

cat > /etc/systemd/system/ttybuffs-self-destruct.timer <<EOF
[Unit]
Description=ttybuffs expiry

[Timer]
OnCalendar=$WHEN UTC
Persistent=true

[Install]
WantedBy=timers.target
EOF

systemctl daemon-reload
systemctl enable --now ttybuffs-self-destruct.timer
systemctl list-timers ttybuffs-self-destruct.timer --no-pager
