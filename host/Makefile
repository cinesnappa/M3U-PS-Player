SRC = ../src/app.c ../src/gfx.c ../src/httpd.c ../src/m3u.c ../src/qrcodegen.c ../src/util.c ../src/yuv.c ../src/xtream.c ../src/proxy.c ../src/font_data.c
CFLAGS = -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -I../src -fsanitize=address,undefined

test: test_main.c host_platform.c $(SRC)
	clang $(CFLAGS) -o test test_main.c host_platform.c $(SRC) -lm -lpthread

clean:
	rm -f test
