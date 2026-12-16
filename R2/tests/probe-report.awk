FILENAME==ARGV[1] && $1=="MTK_PROBE" {
    split($3,identifier,"=")
    split($4,number,"=")
    split($5,tag,"=")
    split($6,errors,"=")
    seq=number[2]+0
    key=identifier[2] ":" tag[2]
    if(seq<0 || seq>=30 || (seq in keys && keys[seq]!=key)) invalid=1
    keys[seq]=key
    seen[seq,$2]=1
    if($2=="status") fault[seq]=errors[2]+0
}
FILENAME==ARGV[2] && /bytes from/ {
    for(field=1;field<=NF;field++) if($field~/^icmp_seq=[0-9]+$/){
        split($field,reply,"=")
        seen[reply[2]+0,"ping"]=1
    }
}
END {
    split("sent status rx write ping",stages," ")
    for(seq=0;seq<30;seq++){
        missing=""
        for(stage=1;stage<=5;stage++){
            name=stages[stage]
            if(seen[seq,name]) count[name]++
            else missing=missing " " name
        }
        if(missing || fault[seq]){
            printf "seq=%d id:pid=%s missing=[%s ] tx_errors=%d\n",seq,keys[seq],missing,fault[seq]
            failed=1
        }
    }
    printf "sent=%d status=%d rx=%d write=%d ping=%d ambiguous=%d\n",count["sent"],count["status"],count["rx"],count["write"],count["ping"],invalid
    if(invalid || failed)exit 1
}
