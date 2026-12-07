package main

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"regexp"
	"strconv"
	"strings"
	"time"
	"unicode/utf8"

	"github.com/Azure/azure-sdk-for-go/sdk/azcore"
	"github.com/Azure/azure-sdk-for-go/sdk/azcore/policy"
	"github.com/Azure/azure-sdk-for-go/sdk/messaging/azservicebus"
)

type command struct {
	Operation, Host, Queue, Topic, Subscription, Token, FromSequence, MessageID string
	SessionID, Subject, CorrelationID, Body, CA                                 string
	Count, Seconds, MaxCell                                                     int
}

type row struct {
	Sequence, ID, Subject, Enqueued, Body string
	Bytes                                 int
}

type result struct {
	Error                             string
	Unknown, Truncated, CellTruncated bool
	Rows                              []row
}

type tokenCredential struct{ value string }

func (c tokenCredential) GetToken(_ context.Context, options policy.TokenRequestOptions) (azcore.AccessToken, error) {
	if len(options.Scopes) != 1 ||
		(options.Scopes[0] != "https://servicebus.azure.net//.default" &&
			options.Scopes[0] != "https://servicebus.azure.net/.default") {
		return azcore.AccessToken{}, errors.New("unexpected token audience")
	}
	return azcore.AccessToken{Token: c.value, ExpiresOn: time.Now().Add(time.Minute)}, nil
}

var namespace = regexp.MustCompile(`^[a-z0-9][a-z0-9-]{4,49}\.servicebus\.(windows\.net|chinacloudapi\.cn|usgovcloudapi\.net)$`)
var entity = regexp.MustCompile(`^[a-zA-Z0-9][a-zA-Z0-9_.-]{0,259}$`)

func validate(c command) error {
	if !namespace.MatchString(c.Host) || c.Token == "" || len(c.Token) > 16384 {
		return errors.New("Azure Service Bus namespace or token is invalid")
	}
	if c.Count < 1 || c.Count > 100 || c.MaxCell < 1 || c.MaxCell > 1048576 || c.Seconds < 1 || c.Seconds > 60 {
		return errors.New("Azure Service Bus limits are invalid")
	}
	switch c.Operation {
	case "publish":
		if (c.Queue == "") == (c.Topic == "") || c.Subscription != "" ||
			(c.Queue != "" && !entity.MatchString(c.Queue)) || (c.Topic != "" && !entity.MatchString(c.Topic)) ||
			c.MessageID == "" || len(c.MessageID) > 128 || len(c.SessionID) > 128 {
			return errors.New("Azure Service Bus publish target is invalid")
		}
	case "peek", "follow":
		if c.Queue != "" {
			if !entity.MatchString(c.Queue) || c.Topic != "" || c.Subscription != "" {
				return errors.New("Azure Service Bus queue is invalid")
			}
		} else if !entity.MatchString(c.Topic) || !entity.MatchString(c.Subscription) {
			return errors.New("Azure Service Bus subscription is invalid")
		}
	default:
		return errors.New("unsupported operation")
	}
	return nil
}

func perform(c command) result {
	if err := validate(c); err != nil {
		return result{Error: err.Error()}
	}
	config := &tls.Config{MinVersion: tls.VersionTLS12, ServerName: c.Host}
	if c.CA != "" {
		config.RootCAs = x509.NewCertPool()
		if !config.RootCAs.AppendCertsFromPEM([]byte(c.CA)) {
			return result{Error: "invalid TLS CA certificate"}
		}
	}
	client, err := azservicebus.NewClient(c.Host, tokenCredential{c.Token}, &azservicebus.ClientOptions{
		TLSConfig: config, ApplicationID: "Quesail", RetryOptions: azservicebus.RetryOptions{MaxRetries: -1},
	})
	if err != nil {
		return result{Error: "failed to initialize Azure Service Bus client"}
	}
	ctx, cancel := context.WithTimeout(context.Background(), time.Duration(c.Seconds)*time.Second)
	defer cancel()
	defer func() {
		cleanup, end := context.WithTimeout(context.Background(), time.Second)
		defer end()
		_ = client.Close(cleanup)
	}()
	if c.Operation == "publish" {
		body, err := base64.StdEncoding.DecodeString(c.Body)
		if err != nil || len(body) > 1048576 {
			return result{Error: "invalid message body"}
		}
		target := c.Queue
		if target == "" {
			target = c.Topic
		}
		sender, err := client.NewSender(target, nil)
		if err != nil {
			return result{Error: "could not create the sender"}
		}
		message := &azservicebus.Message{Body: body, MessageID: &c.MessageID}
		if c.SessionID != "" {
			message.SessionID = &c.SessionID
		}
		if c.Subject != "" {
			message.Subject = &c.Subject
		}
		if c.CorrelationID != "" {
			message.CorrelationID = &c.CorrelationID
		}
		if err = sender.SendMessage(ctx, message, nil); err != nil {
			return result{Unknown: true, Error: fmt.Sprintf("publish outcome unknown (message ID %s)", c.MessageID)}
		}
		return result{Rows: []row{{ID: c.MessageID}}}
	}
	var receiver *azservicebus.Receiver
	if c.Queue != "" {
		receiver, err = client.NewReceiverForQueue(c.Queue, nil)
	} else {
		receiver, err = client.NewReceiverForSubscription(c.Topic, c.Subscription, nil)
	}
	if err != nil {
		return result{Error: "could not open the message browser"}
	}
	sequence, err := strconv.ParseInt(c.FromSequence, 10, 64)
	if err != nil || sequence < 0 {
		return result{Error: "invalid starting sequence number"}
	}

	out := result{Rows: make([]row, 0, c.Count)}
	pending := c.Count
	byteBudget := 4 * 1024 * 1024
	for {
		batch, err := receiver.PeekMessages(ctx, pending, &azservicebus.PeekMessagesOptions{FromSequenceNumber: &sequence})
		if err != nil {
			if c.Operation == "follow" && errors.Is(ctx.Err(), context.DeadlineExceeded) {
				return out
			}
			return result{Error: "Azure Service Bus peek failed. Check the data token, namespace and Listen permissions"}
		}
		if len(batch) == 0 {
			if c.Operation == "peek" {
				return out
			}
			select {
			case <-ctx.Done():
				return out
			case <-time.After(300 * time.Millisecond):
				continue
			}
		}
		for _, message := range batch {
			if message.SequenceNumber == nil || *message.SequenceNumber < sequence {
				return result{Error: "Azure Service Bus returned an invalid sequence"}
			}
			if *message.SequenceNumber == int64(^uint64(0)>>1) {
				pending = 0
			} else {
				sequence = *message.SequenceNumber + 1
			}
			if c.MessageID == "" || c.MessageID == message.MessageID {
				item := row{Sequence: strconv.FormatInt(*message.SequenceNumber, 10), ID: message.MessageID, Bytes: len(message.Body)}
				clip := min(c.MaxCell, len(message.Body), byteBudget)
				item.Body = base64.StdEncoding.EncodeToString(message.Body[:clip])
				out.CellTruncated = out.CellTruncated || clip < len(message.Body)
				byteBudget -= clip
				if message.Subject != nil {
					subject := *message.Subject
					if len(subject) > c.MaxCell {
						subject = subject[:c.MaxCell]
						for !utf8.ValidString(subject) {
							subject = subject[:len(subject)-1]
						}
						out.CellTruncated = true
					}
					item.Subject = subject
				}
				if message.EnqueuedTime != nil {
					item.Enqueued = message.EnqueuedTime.Format(time.RFC3339Nano)
				}
				out.Rows = append(out.Rows, item)
			}
			pending--
			if pending <= 0 || byteBudget <= 0 {
				out.Truncated = true
				return out
			}
		}
		if c.Operation == "peek" {
			return out
		}
	}
}

func main() {
	dec := json.NewDecoder(io.LimitReader(os.Stdin, 4*1024*1024))
	dec.DisallowUnknownFields()
	var c command
	out := result{}
	if err := dec.Decode(&c); err != nil {
		out.Error = "invalid worker request"
	} else {
		c.Host = strings.ToLower(c.Host)
		out = perform(c)
	}
	_ = json.NewEncoder(os.Stdout).Encode(out)
}
