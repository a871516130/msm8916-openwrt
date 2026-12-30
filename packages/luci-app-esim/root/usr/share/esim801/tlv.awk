# BER-TLV, offsets count hex digits. Refuse truncated or ambiguous records.
function fail(){exit 1}
function oct(i,  a,b){
 a=index("0123456789ABCDEF",substr(s,i,1))-1
 b=index("0123456789ABCDEF",substr(s,i+1,1))-1
 if(i+1>length(s)||a<0||b<0)fail()
 return 16*a+b
}
function readtlv(limit,   start,n,k,t){
 start=p;t=oct(p);p+=2
 if(t%32==31){do {t=oct(p);p+=2}while(t>=128)}
 tag=substr(s,start,p-start)
 n=oct(p);p+=2
 if(n>=128){
  k=n-128;if(k<1||k>3)fail()
  n=0;while(k--){n=256*n+oct(p);p+=2}
 }
 stop=p+2*n;if(stop>limit)fail()
 val=substr(s,p,2*n)
}
{
 s=$0;p=1;endpos=length(s)+1
 if(s!~/^[0-9A-F]+$/)fail()
 readtlv(endpos);if(tag!="BF2D"||stop!=endpos)fail()
 readtlv(endpos);if(tag!="A0"||stop!=endpos)fail()
 while(p<endpos){
  readtlv(endpos);if(tag!="E3")fail()
  bound=stop;id=st=nick=sp=name=size=""
  while(p<bound){
   readtlv(bound)
   if(tag=="5A"){if(id!="")fail();id=val}
   if(tag=="9F70"){if(st!="")fail();st=val}
   if(tag=="90")nick=val
   if(tag=="91")sp=val
   if(tag=="92")name=val
   if(tag=="9F25" && length(val)>0 && length(val)<=12 && val~/^[0-7]/)size=val
   p=stop
  }
  # ICCID is still in card byte order. For a 19-digit number the
  # high nibble of byte 10 is F, e.g. F8 decodes to 8 followed by padding.
  if(length(id)!=20 || substr(id,1,18)!~/^[0-9]+$/ || substr(id,19,2)!~/^[0-9F][0-9]$/)fail()
  if(seen["i"id]++ || st!~/^0[01]$/)fail()
  print id "|" st "|" nick "|" sp "|" name "|" size
 }
}
