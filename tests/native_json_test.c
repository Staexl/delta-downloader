#include "../src/native_json.h"
#include <stdio.h>
#include <stdlib.h>

static int checks;
static void check(const char *input,int expected,const char *name) {
    wchar_t output[DD_URL_LEN];
    int actual=json_url(input,output,DD_URL_LEN);
    checks++;
    if(actual!=expected) {
        fprintf(stderr,"FAIL %s: expected %d got %d\n",name,expected,actual);
        exit(1);
    }
}

int main(void) {
    check("{\"url\":\"https://example.com/file.zip\"}",1,"https");
    check(" { \"url\" : \"http:\\/\\/example.com/a\" } \r\n",1,"escaped slash and whitespace");
    check("{\"url\":\"https://example.com/\\u00e9\"}",1,"unicode BMP");
    check("{\"url\":\"https://example.com/\\ud83d\\ude00.zip\"}",1,"surrogate pair");
    check("{\"url\":\"https://example.com/\\ud83d.zip\"}",0,"high surrogate alone");
    check("{\"url\":\"https://example.com/\\ude00.zip\"}",0,"low surrogate alone");
    check("{\"url\":\"https://example.com/\\ud83d\\u0041\"}",0,"bad surrogate pair");
    check("{\"url\":\"https://example.com/a\\b\"}",0,"backspace URL policy");
    check("{\"url\":\"https://example.com/a\\f\"}",0,"form feed URL policy");
    check("{\"url\":\"https://example.com/a\\t\"}",0,"tab URL policy");
    check("{\"url\":\"https://example.com/a\\n\"}",0,"newline URL policy");
    check("{\"url\":\"https://example.com/a\\r\"}",0,"carriage return URL policy");
    check("{\"url\":\"https://example.com/\\u0000\"}",0,"escaped null");
    check("{\"url\":\"https://example.com/\\u0022\"}",0,"escaped quote URL policy");
    check("{\"url\":\"https://example.com/\\\\a\"}",0,"backslash URL policy");
    check("{\"url\":\"https://example.com/a b\"}",0,"raw space URL policy");
    check("{\"url\":\"https://example.com/\\x\"}",0,"invalid escape");
    check("{\"url\":\"https://example.com/\\u12\"}",0,"short unicode");
    check("{\"url\":\"https://example.com/a\"} trailing",0,"trailing data");
    check("{\"url\":\"https://example.com/a\",\"url\":\"https://evil.test\"}",0,"extra property");
    check("{\"url\":\"ftp://example.com/a\"}",0,"unsupported scheme");
    check("",0,"empty");
    check("{",0,"incomplete object");
    check("{\"url\"",0,"missing colon");
    check("{\"url\":",0,"missing string");
    check("{\"url\":\"https://example.com/a\"",0,"missing object end");
    check("{\"url\":\"https://example.com/\xc0\xaf\"}",0,"invalid UTF8");
    /* magnet links */
    check("{\"url\":\"magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567\"}",1,"magnet");
    check("{\"url\":\"MAGNET:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567\"}",1,"magnet upper case scheme");
    check("{\"url\":\"magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567&dn=My%20File.iso&tr=http%3A%2F%2F127.0.0.1%3A80%2Fannounce\"}",1,"magnet with name and tracker");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\u0026dn=a\\/b\"}",1,"magnet with escaped ampersand and slash");
    check("{\"url\":\"magnet:?dn=a@b&xt=urn:btih:ab\"}",1,"magnet may contain at sign");
    check("{\"url\":\"magnet:xt=urn:btih:ab\"}",0,"magnet without question mark");
    check("{\"url\":\"magnet:\"}",0,"magnet scheme only");
    check("{\"url\":\"magnet:?xt=urn:btih:ab dn=x\"}",0,"magnet raw space");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\u0022 --state C:\\evil\"}",0,"magnet escaped quote and option");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\\"\"}",0,"magnet quote");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\\\\"}",0,"magnet trailing backslash");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\u0000\"}",0,"magnet escaped null");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\n&dn=x\"}",0,"magnet newline");
    check("{\"url\":\"xmagnet:?xt=urn:btih:ab\"}",0,"magnet scheme prefix");
    check("{\"url\":\" magnet:?xt=urn:btih:ab\"}",0,"magnet leading space");
    check("{\"url\":\"javascript:alert(1)\"}",0,"javascript scheme");
    check("{\"url\":\"file:///C:/x.torrent\"}",0,"file scheme");
    check("{\"url\":\"C:\\x.torrent\"}",0,"local torrent path");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\u0020dn=x\"}",0,"magnet escaped space");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\u007f\"}",0,"magnet escaped DEL");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\u005c\"}",0,"magnet escaped backslash");
    check("{\"url\":\"https://user\u0040example.com/a\"}",0,"escaped at sign credentials");
    /* credentials */
    check("{\"url\":\"http://user:pw@example.com/a\"}",0,"credentials");
    check("{\"url\":\"https://user@example.com/a\"}",0,"user name only");
    check("{\"url\":\"https://example.com/a@b?x=@#@\"}",1,"at sign after the host is fine");
    check("{\"url\":\"https://example.com@evil.test/a\"}",0,"host look-alike before at sign");
    /* length: a long magnet (many trackers) fits, one past the limit does not */
    {
        char *json=malloc(DD_URL_LEN+64);
        if(!json)return 1;
        const char *head="{\"url\":\"magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567&tr=";
        size_t hl=strlen(head);
        memcpy(json,head,hl);
        for(int len=4094;len<=4096;len++) {
            size_t body=(size_t)len-(hl-8);
            memset(json+hl,'a',body);
            strcpy(json+hl+body,"\"}");
            check(json,len<=4095?1:0,len==4095?"magnet 4095 chars":len==4094?"magnet 4094 chars":"magnet 4096 chars");
        }
        free(json);
    }
    wchar_t small[8];
    if(json_url("{\"url\":\"https://example.com/a\"}",small,8))return 1;
    const char *full="{\"url\":\"https://example.com/\\ud83d\\ude00.zip\"}";
    size_t length=strlen(full);
    char *prefix=calloc(length+1,1);
    if(!prefix)return 1;
    for(size_t i=0;i<length;i++) {
        memcpy(prefix,full,i);
        prefix[i]=0;
        check(prefix,0,"every truncated prefix");
    }
    free(prefix);
    wchar_t unicode[DD_URL_LEN];
    if(!json_url(full,unicode,DD_URL_LEN)||!wcsstr(unicode,L"\xd83d\xde00.zip"))return 1;
    printf("PASS %d JSON URL cases, output-capacity and exact surrogate-decoding checks\n",checks);
    return 0;
}
