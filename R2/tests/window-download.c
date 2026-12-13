#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

static int set_buffer(void *context,curl_socket_t socket_fd,curlsocktype purpose){
    int requested=*(int *)context,actual=0;
    socklen_t length=sizeof actual;
    if(purpose!=CURLSOCKTYPE_IPCXN)return CURL_SOCKOPT_ERROR;
    if(requested && setsockopt(socket_fd,SOL_SOCKET,SO_RCVBUF,&requested,sizeof requested))
        return CURL_SOCKOPT_ERROR;
    if(getsockopt(socket_fd,SOL_SOCKET,SO_RCVBUF,&actual,&length))return CURL_SOCKOPT_ERROR;
    printf("SO_RCVBUF=%d\n",actual);
    return CURL_SOCKOPT_OK;
}

static size_t discard(char *data,size_t width,size_t count,void *context){
    (void)data;
    (void)context;
    return width*count;
}

int main(int argc,char **argv){
    if(argc!=4 || strncmp(argv[1],"utun",4))return 2;
    int requested=atoi(argv[3]);
    if(requested!=0 && requested!=16384)return 2;
    CURL *client=curl_easy_init();
    if(!client)return 3;
    if(curl_easy_setopt(client,CURLOPT_URL,"https://www.apple.com/") ||
       curl_easy_setopt(client,CURLOPT_INTERFACE,argv[1]) ||
       curl_easy_setopt(client,CURLOPT_IPRESOLVE,CURL_IPRESOLVE_V4) ||
       curl_easy_setopt(client,CURLOPT_TIMEOUT,12L) ||
       curl_easy_setopt(client,CURLOPT_PROXY,"") ||
       curl_easy_setopt(client,CURLOPT_WRITEFUNCTION,discard) ||
       curl_easy_setopt(client,CURLOPT_SOCKOPTFUNCTION,set_buffer) ||
       curl_easy_setopt(client,CURLOPT_SOCKOPTDATA,&requested))return 4;
    CURLcode result=curl_easy_perform(client);
    char *address=NULL;
    long status=0;
    curl_off_t bytes=0;
    double seconds=0;
    curl_easy_getinfo(client,CURLINFO_LOCAL_IP,&address);
    curl_easy_getinfo(client,CURLINFO_RESPONSE_CODE,&status);
    curl_easy_getinfo(client,CURLINFO_SIZE_DOWNLOAD_T,&bytes);
    curl_easy_getinfo(client,CURLINFO_TOTAL_TIME,&seconds);
    printf("%ld %s %lld %.3f %s\n",status,address?address:"-", (long long)bytes,
           seconds,curl_easy_strerror(result));
    int valid=result==CURLE_OK && status==200 && bytes>0 && address && !strcmp(address,argv[2]);
    curl_easy_cleanup(client);
    return valid?0:1;
}
