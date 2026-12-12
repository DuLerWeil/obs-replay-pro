package ipcclient

import (
	"errors"
	"net"
	"testing"

	"github.com/DuLerWeil/obs-replay-pro/core/ipc"
)

func TestHandshakeAccepted(t *testing.T) {
	client, server := net.Pipe()
	defer client.Close()
	defer server.Close()

	done := make(chan error, 1)
	go func() {
		defer close(done)
		hello, err := ipc.ReadMessage(server)
		if err != nil {
			done <- err
			return
		}
		if hello.Type != ipc.TypeHello {
			done <- errors.New("expected hello")
			return
		}
		ack, err := ipc.NewMessage(hello.ID, ipc.TypeHelloAck, struct {
			Accepted bool `json:"accepted"`
		}{Accepted: true})
		if err == nil {
			err = ipc.WriteMessage(server, ack)
		}
		done <- err
	}()

	session := NewSession(client)
	if err := session.Handshake("desktop"); err != nil {
		t.Fatal(err)
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
}

func TestHandshakeRejected(t *testing.T) {
	client, server := net.Pipe()
	defer client.Close()
	defer server.Close()

	go func() {
		_, _ = ipc.ReadMessage(server)
		message, _ := ipc.NewMessage(1, ipc.TypeHelloAck, struct {
			Accepted bool   `json:"accepted"`
			Reason   string `json:"reason"`
		}{Accepted: false, Reason: "version mismatch"})
		_ = ipc.WriteMessage(server, message)
	}()

	err := NewSession(client).Handshake("desktop")
	if !errors.Is(err, ErrHandshakeRejected) {
		t.Fatalf("got %v, want ErrHandshakeRejected", err)
	}
}

func TestHandshakeRequiresClientName(t *testing.T) {
	client, server := net.Pipe()
	defer client.Close()
	defer server.Close()

	err := NewSession(client).Handshake("")
	if !errors.Is(err, ipc.ErrInvalidMessage) {
		t.Fatalf("got %v, want ipc.ErrInvalidMessage", err)
	}
}

func TestHandshakeRejectsMismatchedResponseID(t *testing.T) {
	client, server := net.Pipe()
	defer client.Close()
	defer server.Close()

	go func() {
		_, _ = ipc.ReadMessage(server)
		message, _ := ipc.NewMessage(999, ipc.TypeHelloAck, struct {
			Accepted bool `json:"accepted"`
		}{Accepted: true})
		_ = ipc.WriteMessage(server, message)
	}()

	err := NewSession(client).Handshake("desktop")
	if !errors.Is(err, ErrHandshakeRejected) {
		t.Fatalf("got %v, want ErrHandshakeRejected", err)
	}
}
