# Disposable PAM policy for current-desktop integration tests.
mkdir "$dir/scripts"
cp scripts/current-desktop.sh "$dir/scripts/"
ln -s "$PWD/build-host" "$dir/build-host"
bash scripts/generate-self-signed-cert.sh "$dir" 2>/dev/null
cat > "$dir/check" <<'CHECK'
case "$PAM_TYPE" in
    auth)
        IFS= read -r -d '' value || true
        [[ $value == 'fixture' ]] ;;
    account) [[ ! -e "$1/deny" ]] ;;
    *) echo "$PAM_TYPE" >> "$1/events" ;;
esac
CHECK
cat > "$dir/scripts/qilanterdp.pam" <<POLICY
auth required pam_exec.so expose_authtok /bin/bash $dir/check $dir
auth required pam_permit.so
account required pam_exec.so /bin/bash $dir/check $dir
session required pam_exec.so /bin/bash $dir/check $dir
POLICY
