//go:build !linux && !darwin && !windows

package webapi

import "errors"

func diskUsage(string) (total, free uint64, err error) {
	return 0, 0, errors.New("disk usage is not available on this platform")
}
