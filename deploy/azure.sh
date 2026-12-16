#!/usr/bin/env bash
# Create an Azure VM (works on the free Azure for Students plan) running ttybuffs.
# Needs the Azure CLI, logged in: `az login`.
#
#   bash deploy/azure.sh                      # VM + service, prints the ssh command for players
#   EXPIRE_DAYS=60 bash deploy/azure.sh       # also delete everything automatically after 60 days
#
# Settings (environment): RG, LOCATION, VM_SIZE, DNS_LABEL, PORT, EXPIRE_DAYS.
# Tear down by hand any time:  az group delete --name "$RG" --yes
set -euo pipefail

RG="${RG:-ttybuffs-rg}"
LOCATION="${LOCATION:-westus3}"          # Arizona, closest to Boulder; student plans may limit regions
VM_SIZE="${VM_SIZE:-Standard_B2ats_v2}"  # 2 vCPU / 1 GB, free-tier eligible on student accounts
DNS_LABEL="${DNS_LABEL:-ttybuffs}"       # -> <label>.<location>.cloudapp.azure.com (must be unique)
PORT="${PORT:-2222}"
EXPIRE_DAYS="${EXPIRE_DAYS:-}"
VM=ttybuffs

command -v az >/dev/null || { echo "install the Azure CLI first (brew install azure-cli), then az login" >&2; exit 1; }
az account show -o none || { echo "run: az login" >&2; exit 1; }

echo "==> resource group $RG in $LOCATION"
az group create -n "$RG" -l "$LOCATION" -o none
rg_id=$(az group show -n "$RG" --query id -o tsv)

identity=()
if [ -n "$EXPIRE_DAYS" ]; then
    # The VM gets an identity that may delete only this resource group, for the self-destruct timer.
    identity=(--assign-identity "[system]" --role Contributor --scope "$rg_id")
fi

echo "==> VM $VM ($VM_SIZE, Ubuntu 24.04)"
az vm create -g "$RG" -n "$VM" -l "$LOCATION" \
    --image Ubuntu2404 --size "$VM_SIZE" \
    --admin-username azureuser --generate-ssh-keys \
    --public-ip-sku Standard --public-ip-address-dns-name "$DNS_LABEL" \
    ${identity[@]+"${identity[@]}"} -o none
az vm open-port -g "$RG" -n "$VM" --port "$PORT" --priority 1010 -o none

RAW="${RAW:-https://raw.githubusercontent.com/brockbenton/ttybuffs/main/deploy}"

echo "==> installing ttybuffs on the VM (bakes the campus; takes a few minutes)"
az vm run-command invoke -g "$RG" -n "$VM" --command-id RunShellScript \
    --scripts "curl -fsSL $RAW/install.sh -o /root/ttybuffs-install.sh && PORT=$PORT bash /root/ttybuffs-install.sh" \
    --query "value[].message" -o tsv | tail -12

if [ -n "$EXPIRE_DAYS" ]; then
    when=$(date -u -d "+$EXPIRE_DAYS days" '+%Y-%m-%d %H:%M:%S' 2>/dev/null || date -u -v+"$EXPIRE_DAYS"d '+%Y-%m-%d %H:%M:%S')
    echo "==> self-destruct at $when UTC"
    az vm run-command invoke -g "$RG" -n "$VM" --command-id RunShellScript \
        --scripts "curl -fsSL $RAW/self-destruct.sh -o /root/ttybuffs-self-destruct.sh && WHEN='$when' bash /root/ttybuffs-self-destruct.sh" \
        --query "value[].message" -o tsv | tail -4
fi

host="$DNS_LABEL.$LOCATION.cloudapp.azure.com"
echo
echo "Players connect with:  ssh -C -p $PORT $host"
echo "Admin (you):           ssh azureuser@$host"
echo "Update to latest main: ssh azureuser@$host 'sudo bash /opt/ttybuffs/deploy/install.sh'"
echo "Live logs:             ssh azureuser@$host 'journalctl -u ttybuffs -f'"
echo "Delete everything:     az group delete --name $RG --yes"
