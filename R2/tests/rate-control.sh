#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
source ./env.sh

temporary=$(mktemp -d "${TMPDIR:-/tmp}/mtk-rate-control.XXXXXXXX")
cleanup(){
  for marker in control.rate.6 control.rate.18; do
    if [ -L "$temporary/$marker" ] || [ -f "$temporary/$marker" ]; then
      unlink "$temporary/$marker"
    elif [ -d "$temporary/$marker" ]; then
      rmdir "$temporary/$marker"
    fi
  done
  for file in authorize.scpt rate-control.h test.c test-rate-control; do
    [ ! -e "$temporary/$file" ] || unlink "$temporary/$file"
  done
  rmdir "$temporary"
}
trap cleanup EXIT

bash -n tests/scoped-load.sh
/usr/bin/osacompile -o "$temporary/authorize.scpt" menu/authorize.applescript >/dev/null

! grep -q 'MTK_RATE_TEST' menu/authorize.applescript src/online.h tests/scoped-load.sh
grep -Fq 'unset MTK_QUEUE_TEST MTK_SCOPED_RATE_TEST' menu/authorize.applescript
grep -Fq 'MTK_SCOPED_RATE_TEST=rates' menu/authorize.applescript
grep -Fq 'export MTK_CANCEL_PATH=\"$log.stop\"' menu/authorize.applescript
grep -Fq 'rate6="$log.stop.rate.6"' tests/scoped-load.sh
grep -Fq 'rate18="$log.stop.rate.18"' tests/scoped-load.sh
grep -Fq 'if diagnosticMode is "windows" then set diagnostic to diagnostic & "export MTK_DATA_RATE=12; "' menu/authorize.applescript

awk '
  /^enum \{ SCOPED_RATE_PATH_SIZE=/ { copy=1 }
  copy && /^static void online_status/ { exit }
  copy { print }
' src/online.h > "$temporary/rate-control.h"

if [ ! -s "$temporary/rate-control.h" ]; then
  echo "未提取到速率控制代码" >&2
  exit 1
fi
if grep -Eq '(^|[^A-Za-z_])(open|read|mkfifo)[[:space:]]*\(' "$temporary/rate-control.h"; then
  echo "速率控制不应打开文件或管道" >&2
  exit 1
fi

cat > "$temporary/test.c" <<'EOF'
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t g_data_rate=0x4a;

static int set_data_rate(const char *value){
    if(!strcmp(value,"6"))g_data_rate=0x4b;
    else if(!strcmp(value,"12"))g_data_rate=0x4a;
    else if(!strcmp(value,"18"))g_data_rate=0x4e;
    else return -1;
    return 0;
}

#include "rate-control.h"

static int failures;

static void check(int condition,const char *message){
    if(condition)return;
    fprintf(stderr,"FAIL %s\n",message);
    failures++;
}

static void remove_path(const char *path){
    if(unlink(path))rmdir(path);
}

int main(int argc,char **argv){
    if(argc!=2)return 2;
    struct scoped_rate_control control;
    char six[256],eighteen[256];
    snprintf(six,sizeof six,"%s.rate.6",argv[1]);
    snprintf(eighteen,sizeof eighteen,"%s.rate.18",argv[1]);

    check(scoped_rate_control_init(&control,0,"rates",argv[1])==0 && !control.enabled,
          "primary mode must disable scoped rates");
    check(scoped_rate_control_init(&control,1,"rates",NULL)==-1,
          "missing marker base must be rejected");
    check(scoped_rate_control_init(&control,1,"rates","")==-1,
          "empty marker base must be rejected");
    check(scoped_rate_control_init(&control,1,"rates",argv[1])==0 && control.enabled,
          "scoped rates initialization failed");
    check(!strcmp(control.marker_6,six) && !strcmp(control.marker_18,eighteen),
          "marker paths must derive from the stop marker");
    check(g_data_rate==0x4a && control.target==12,
          "default configured rate must be 12 Mbps");

    check(!mkdir(six,0700),"create 6 Mbps marker");
    scoped_rate_control_poll(&control);
    check(g_data_rate==0x4b && control.target==6,"switch to 6 Mbps");

    check(!mkdir(eighteen,0700),"create conflicting 18 Mbps marker");
    scoped_rate_control_poll(&control);
    check(g_data_rate==0x4b && control.target==6,"conflicting markers must retain configuration");
    remove_path(six);
    scoped_rate_control_poll(&control);
    check(g_data_rate==0x4e && control.target==18,"switch to 18 Mbps after conflict clears");

    remove_path(eighteen);
    int file=open(six,O_CREAT|O_WRONLY|O_TRUNC,0600);
    check(file>=0,"create regular file marker");
    if(file>=0)close(file);
    scoped_rate_control_poll(&control);
    check(g_data_rate==0x4a && control.target==12,"regular files must not select a rate");
    remove_path(six);

    check(!symlink("/tmp",six),"create symlink marker");
    scoped_rate_control_poll(&control);
    check(g_data_rate==0x4a && control.target==12,"symlinks must not select a rate");
    remove_path(six);

    check(!mkdir(six,0700),"recreate 6 Mbps marker");
    scoped_rate_control_poll(&control);
    check(g_data_rate==0x4b && control.target==6,"return to 6 Mbps");
    remove_path(six);
    scoped_rate_control_poll(&control);
    check(g_data_rate==0x4a && control.target==12,"no markers must restore 12 Mbps");

    if(failures)return 1;
    puts("rate-control: PASS");
    return 0;
}
EOF

"$CC" -arch x86_64 -isysroot "$SDKROOT" -std=c11 -Wall -Wextra -Werror \
  -I"$temporary" "$temporary/test.c" -o "$temporary/test-rate-control"
sign_bin "$temporary/test-rate-control"
"$temporary/test-rate-control" "$temporary/control"

echo "脚本与 AppleScript 离线检查通过"
