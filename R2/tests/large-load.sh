#!/bin/bash
set -eu
LC_ALL=C
export LC_ALL

usage(){
  cat >&2 <<'EOF'
用法:
  large-load.sh preflight URL EXPECTED_BYTES TIMEOUT_SECONDS
  large-load.sh run IFACE SOURCE_IP URL EXPECTED_BYTES TIMEOUT_SECONDS OUTPUT_DIR LABEL
EOF
  exit 2
}

is_uint(){
  case "$1" in ''|*[!0-9]*) return 1 ;; *) return 0 ;; esac
}

parse_header(){
  awk '
    /^HTTP\// { code=$2; header_length=""; type="" }
    tolower($1)=="content-length:" { header_length=$2 }
    tolower($1)=="content-type:" { type=$2 }
    END {
      gsub(/\r/,"",header_length)
      gsub(/\r/,"",type)
      print code "|" header_length "|" type
    }
  ' "$1"
}

check_url(){
  case "$1" in https://*|[Hh][Tt][Tt][Pp][Ss]://*) ;; *) echo '仅允许 HTTPS 测试资源' >&2; return 2 ;; esac
}

[ "$#" -ge 1 ] || usage
operation=$1
shift

case "$operation" in
  preflight)
    [ "$#" -eq 3 ] || usage
    url=$1 expected=$2 timeout=$3
    check_url "$url"
    is_uint "$expected" && is_uint "$timeout" || usage
    [ "$expected" -ge 16777216 ] || { echo '测试资源至少需要 16 MiB' >&2; exit 2; }
    [ "$timeout" -ge 10 ] || { echo '超时不能短于 10 秒' >&2; exit 2; }
    directory=$(mktemp -d "${TMPDIR:-/tmp}/mtk-large-preflight.XXXXXXXX")
    headers="$directory/headers"
    writeout="$directory/writeout"
    errors="$directory/errors"
    curl_rc=0
    curl -4 -I -sS -f --noproxy '*' --proto '=https' --http1.1 \
      --connect-timeout 10 --max-time "$timeout" --max-redirs 0 \
      --output /dev/null --dump-header "$headers" \
      --write-out '%{http_code}|%{size_download}|%{time_total}|%{local_ip}|%{local_port}|%{num_redirects}|%{url_effective}|%{content_type}|%{remote_ip}|%{remote_port}\n' \
      "$url" >"$writeout" 2>"$errors" || curl_rc=$?
    header_info=$(parse_header "$headers")
    write_info=$(cat "$writeout")
    IFS='|' read -r header_http content_length content_type <<EOF
$header_info
EOF
    IFS='|' read -r curl_http size seconds local_ip local_port redirects effective response_type remote_ip remote_port <<EOF
$write_info
EOF
    status=fail
    if [ "$curl_rc" -eq 0 ] && [ "$header_http" = 200 ] && [ "$curl_http" = 200 ] &&
       [ "$content_length" = "$expected" ] && [ "$redirects" = 0 ] &&
       [ "$effective" = "$url" ] && [ -n "$content_type" ]; then
      status=ok
    fi
    printf 'LARGE_PREFLIGHT status=%s curl_rc=%d http=%s content_length=%s expected=%s timeout=%s local_ip=%s local_port=%s remote_ip=%s remote_port=%s redirects=%s effective=%s content_type=%s evidence=%s\n' \
      "$status" "$curl_rc" "${curl_http:-NA}" "${content_length:-NA}" "$expected" "$timeout" \
      "${local_ip:-NA}" "${local_port:-NA}" "${remote_ip:-NA}" "${remote_port:-NA}" "${redirects:-NA}" "${effective:-NA}" \
      "${response_type:-NA}" "$directory"
    if [ "$status" != ok ]; then
      cat "$errors" >&2
      exit 1
    fi
    ;;
  run)
    [ "$#" -eq 7 ] || usage
    iface=$1 source_ip=$2 url=$3 expected=$4 timeout=$5 output_dir=$6 label=$7
    check_url "$url"
    is_uint "$expected" && is_uint "$timeout" || usage
    [ "$expected" -ge 16777216 ] || { echo '测试资源至少需要 16 MiB' >&2; exit 2; }
    [ "$timeout" -ge 10 ] || { echo '超时不能短于 10 秒' >&2; exit 2; }
    case "$iface" in utun[0-9]*) ;; *) echo "无效的限定接口: $iface" >&2; exit 2 ;; esac
    case "$source_ip" in
      *[!0-9.]*|.*|*.) echo "无效的 IPv4 源地址: $source_ip" >&2; exit 2 ;;
    esac
    case "$label" in ''|*[!A-Za-z0-9._-]*) echo "无效的运行标签: $label" >&2; exit 2 ;; esac
    [ -d "$output_dir" ] || { echo "输出目录不存在: $output_dir" >&2; exit 2; }
    ifconfig_output=$(ifconfig "$iface" 2>&1) || {
      echo "无法读取限定接口 $iface: $ifconfig_output" >&2
      exit 1
    }
    if ! printf '%s\n' "$ifconfig_output" | awk -v ip="$source_ip" '$1=="inet" && $2==ip {found=1} END{exit !found}'; then
      echo "源地址 $source_ip 不属于限定接口 $iface" >&2
      exit 1
    fi

    headers="$output_dir/$label.headers"
    writeout="$output_dir/$label.writeout"
    errors="$output_dir/$label.curl-error"
    result="$output_dir/$label.result"
    curl_rc=0
    curl -4 -sS -f --noproxy '*' --proto '=https' --http1.1 \
      --interface "$iface" --connect-timeout 10 --max-time "$timeout" --max-redirs 0 \
      --output /dev/null --dump-header "$headers" \
      --write-out '%{http_code}|%{local_ip}|%{local_port}|%{size_download}|%{time_total}|%{time_starttransfer}|%{time_connect}|%{time_appconnect}|%{speed_download}|%{num_redirects}|%{url_effective}|%{content_type}|%{remote_ip}|%{remote_port}\n' \
      "$url" >"$writeout" 2>"$errors" || curl_rc=$?
    header_info=$(parse_header "$headers")
    write_info=$(cat "$writeout")
    IFS='|' read -r header_http content_length header_type <<EOF
$header_info
EOF
    IFS='|' read -r http local_ip local_port bytes seconds starttransfer connect appconnect speed redirects effective content_type remote_ip remote_port <<EOF
$write_info
EOF
    status=fail
    reason=none
    if [ "$curl_rc" -ne 0 ]; then
      reason=curl-error
    elif [ "${http:-0}" != 200 ] || [ "${header_http:-0}" != 200 ]; then
      reason=http-status
    elif [ "${content_length:-0}" != "$expected" ] || [ "${bytes:-0}" != "$expected" ]; then
      reason=length
    elif [ "${local_ip:-}" != "$source_ip" ]; then
      reason=source-ip
    elif [ "${redirects:-1}" != 0 ] || [ "${effective:-}" != "$url" ]; then
      reason=resource-changed
    elif [ -z "${content_type:-}" ]; then
      reason=content-type
    elif ! awk -v seconds="${seconds:-0}" 'BEGIN{exit !(seconds>0)}'; then
      reason=duration
    else
      status=ok
    fi
    bytes_per_second=0
    mib_per_second=0
    if awk -v bytes="${bytes:-0}" -v seconds="${seconds:-0}" 'BEGIN{exit !(bytes>0 && seconds>0)}'; then
      bytes_per_second=$(awk -v bytes="$bytes" -v seconds="$seconds" 'BEGIN{printf "%.3f",bytes/seconds}')
      mib_per_second=$(awk -v bytes="$bytes" -v seconds="$seconds" 'BEGIN{printf "%.6f",bytes/seconds/1048576}')
    fi
    printf 'LARGE_RESULT label=%s status=%s reason=%s interface=%s source_ip=%s local_port=%s remote_ip=%s remote_port=%s http=%s content_length=%s bytes=%d expected=%d seconds=%s starttransfer=%s connect=%s appconnect=%s bytes_per_second=%s MiB_per_second=%s curl_speed=%s redirects=%s effective=%s content_type=%s curl_rc=%d evidence=%s\n' \
      "$label" "$status" "$reason" "$iface" "$source_ip" "${local_port:-NA}" "${remote_ip:-NA}" "${remote_port:-NA}" \
      "${http:-NA}" "${content_length:-NA}" "${bytes:-0}" "$expected" \
      "${seconds:-0}" "${starttransfer:-0}" "${connect:-0}" "${appconnect:-0}" \
      "$bytes_per_second" "$mib_per_second" "${speed:-0}" "${redirects:-NA}" \
      "${effective:-NA}" "${content_type:-NA}" "$curl_rc" "$output_dir" | tee "$result"
    if [ "$status" != ok ]; then
      cat "$errors" >&2
      exit 1
    fi
    ;;
  *) usage ;;
esac
