//go:build !linux

package main

import (
	"errors"
	"net"
	"net/netip"
)

type back struct{}

func newBack(*hub) (*back, error) { return nil, errors.New("-batch needs Linux") }

func (*back) open(*session, netip.Addr, netip.AddrPort) (gameConn, error) { return nil, errFull }

func newBatchedConn(c *net.UDPConn) net.PacketConn { return c }
