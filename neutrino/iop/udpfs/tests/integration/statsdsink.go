// statsdsink: test-only DogStatsD UDP listener. It appends every datagram to a
// file, one per line. Usage: statsdsink 127.0.0.1:PORT OUTFILE
package main

import (
	"net"
	"os"
)

func main() {
	a, err := net.ResolveUDPAddr("udp4", os.Args[1])
	if err != nil {
		panic(err)
	}
	c, err := net.ListenUDP("udp4", a)
	if err != nil {
		panic(err)
	}
	f, err := os.OpenFile(os.Args[2], os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o644)
	if err != nil {
		panic(err)
	}
	buf := make([]byte, 2048)
	for {
		n, _, err := c.ReadFromUDP(buf)
		if err != nil {
			return
		}
		f.Write(append(append([]byte{}, buf[:n]...), '\n'))
	}
}
