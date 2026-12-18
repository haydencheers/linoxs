/t/bin/net serve 9000 & 
/t/bin/net client net_loop 127.0.0.1 9000; s=$?; kill $!; exit $s
