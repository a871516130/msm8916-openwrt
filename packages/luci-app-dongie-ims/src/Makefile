# Build the tiny AF_UNIX CGI bridge used by the LuCI view to read
# /var/run/dongie-ims/api.sock (uhttpd CGI runs as nobody, which is added
# to the dongie group by dongie-ims.init; no setuid/setgid needed).

all: dongie-api

dongie-api: dongie-api.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -Os -Wall -Wextra -o $@ $<

clean:
	rm -f dongie-api

compile: dongie-api

install: dongie-api
	install -d -m0755 $(DESTDIR)/www/cgi-bin
	install -m0755 dongie-api $(DESTDIR)/www/cgi-bin/dongie-api
