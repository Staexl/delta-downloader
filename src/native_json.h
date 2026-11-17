#ifndef DD_NATIVE_JSON_H
#define DD_NATIVE_JSON_H
#include "delta.h"
#include <string.h>
#include <wchar.h>

static int json_hex4(const char **cursor,const char *end,unsigned *value) {
    if(end-*cursor<4)return 0;
    unsigned result=0;
    for(int i=0;i<4;i++) {
        unsigned char c=(unsigned char)*(*cursor)++;
        result*=16;
        if(c>='0'&&c<='9')result+=c-'0';
        else if(c>='a'&&c<='f')result+=c-'a'+10;
        else if(c>='A'&&c<='F')result+=c-'A'+10;
        else return 0;
    }
    *value=result;
    return 1;
}

static int json_url(const char *s,wchar_t *out,int cap) {
    const char *p=s,*end=s+strlen(s);
    char bytes[DD_URL_LEN*4];
    size_t n=0;
    while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n')p++;
    if(p>=end||*p++!='{')return 0;
    while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n')p++;
    if(strncmp(p,"\"url\"",5))return 0;
    p+=5;
    while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n')p++;
    if(p>=end||*p++!=':')return 0;
    while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n')p++;
    if(p>=end||*p++!='"')return 0;
    while(*p&&*p!='"') {
        unsigned cp=(unsigned char)*p++;
        if(cp=='\\') {
            if(p>=end)return 0;
            cp=(unsigned char)*p++;
            if(cp=='u') {
                if(!json_hex4(&p,end,&cp))return 0;
                if(cp>=0xd800&&cp<=0xdbff) {
                    unsigned low;
                    if(end-p<6||p[0]!='\\'||p[1]!='u')return 0;
                    p+=2;
                    if(!json_hex4(&p,end,&low)||low<0xdc00||low>0xdfff)return 0;
                    cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);
                } else if(cp>=0xdc00&&cp<=0xdfff)return 0;
            } else {
                switch(cp) {
                    case 'b':cp='\b';break;
                    case 'f':cp='\f';break;
                    case 't':cp='\t';break;
                    case 'n':cp='\n';break;
                    case 'r':cp='\r';break;
                    case '\\':case '/':case '"':break;
                    default:return 0;
                }
            }
            /* JSON controls are decoded, then rejected by the URL policy. */
            if(cp<=0x20||cp==0x7f||cp=='"'||cp=='\\')return 0;
            if(n+4>=sizeof(bytes))return 0;
            if(cp<0x80)bytes[n++]=(char)cp;
            else if(cp<0x800) {
                bytes[n++]=(char)(0xc0|(cp>>6));
                bytes[n++]=(char)(0x80|(cp&63));
            } else if(cp<0x10000) {
                bytes[n++]=(char)(0xe0|(cp>>12));
                bytes[n++]=(char)(0x80|((cp>>6)&63));
                bytes[n++]=(char)(0x80|(cp&63));
            } else {
                bytes[n++]=(char)(0xf0|(cp>>18));
                bytes[n++]=(char)(0x80|((cp>>12)&63));
                bytes[n++]=(char)(0x80|((cp>>6)&63));
                bytes[n++]=(char)(0x80|(cp&63));
            }
        } else {
            if(cp<=0x20||cp==0x7f||n+1>=sizeof(bytes))return 0;
            bytes[n++]=(char)cp;
        }
    }
    if(p>=end||*p++!='"')return 0;
    while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n')p++;
    if(p>=end||*p++!='}')return 0;
    while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n')p++;
    if(*p)return 0;
    bytes[n]=0;
    if(!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes,-1,out,cap))return 0;
    if(wcschr(out,L'\\')||wcschr(out,L'"'))return 0;
    if(!_wcsnicmp(out,L"magnet:?",8))return 1;
    int web=!_wcsnicmp(out,L"http://",7)?7:!_wcsnicmp(out,L"https://",8)?8:0;
    if(!web)return 0;
    /* No sign-in details in the link: user:password@host would be stored and shown in the list. */
    for(const wchar_t *c=out+web;*c&&*c!=L'/'&&*c!=L'?'&&*c!=L'#';c++)if(*c==L'@')return 0;
    return 1;
}
#endif
