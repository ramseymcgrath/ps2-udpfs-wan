package fs

import (
	"errors"
	"io"
	"math"
	"os"

	"github.com/pcm720/udpfsd/udpfs"
)

// Positional I/O for the v2 server: reads and writes carry their own offset
// (pread/pwrite), so pipelined requests and different sessions never share a
// file position. The per-handle lock still serializes access to one handle (a
// CachedReader's block cache is not thread-safe). Different handles proceed
// in parallel.

var _ udpfs.PositionalFS = (*Backend)(nil)

var errNotPositional = errors.New("fs: handle does not support positional I/O")

// ReadAt reads up to len(buf) bytes at off. A short count at end of file is
// not an error.
func (s *Backend) ReadAt(handle int32, off int64, buf []byte) (int, error) {
	f := s.getFile(handle)
	if f == nil {
		return 0, os.ErrInvalid
	}
	if off < 0 {
		return 0, os.ErrInvalid
	}
	ra, ok := f.obj.(io.ReaderAt)
	if !ok {
		return 0, errNotPositional
	}
	f.Lock()
	defer f.Unlock()
	n, err := ra.ReadAt(buf, off)
	if err == io.EOF {
		err = nil
	}
	if err != nil {
		logger().Warn("read failed", "path", f.Name(), "offset", off, "err", err)
	}
	return n, err
}

// WriteAt writes b at off and makes it durable (fsync) before returning.
func (s *Backend) WriteAt(handle int32, off int64, b []byte) (int, error) {
	f := s.getFile(handle)
	if f == nil {
		return 0, os.ErrInvalid
	}
	if off < 0 {
		return 0, os.ErrInvalid
	}
	if !f.canWrite() {
		return 0, os.ErrPermission
	}
	wa, ok := f.obj.(io.WriterAt)
	if !ok {
		return 0, errNotPositional
	}
	f.Lock()
	defer f.Unlock()
	if err := s.checkCardEnd(handle, f, off, len(b)); err != nil {
		return 0, err
	}
	n, err := wa.WriteAt(b, off)
	if err != nil {
		logger().Warn("write failed", "path", f.Name(), "offset", off, "err", err)
		return n, err
	}
	if err := syncObj(f); err != nil {
		logger().Warn("fsync failed", "path", f.Name(), "err", err)
		return n, err
	}
	return n, nil
}

// WriteCur writes b at the handle's current position (legacy WRITE without an
// explicit offset) and fsyncs.
func (s *Backend) WriteCur(handle int32, b []byte) (int, error) {
	f := s.getFile(handle)
	if f == nil {
		return 0, os.ErrInvalid
	}
	if !f.canWrite() {
		return 0, os.ErrPermission
	}
	f.Lock()
	defer f.Unlock()
	off, err := f.Seek(0, io.SeekCurrent)
	if err != nil {
		return 0, err
	}
	if err := s.checkCardEnd(handle, f, off, len(b)); err != nil {
		return 0, err
	}
	n, err := f.Write(b)
	if err != nil {
		return n, err
	}
	return n, syncObj(f)
}

// checkCardEnd refuses a write of n bytes at off that ends past maxCardSize in
// a file in VMC.
func (s *Backend) checkCardEnd(handle int32, f *fileHandle, off int64, n int) error {
	if handle != udpfs.BlockDeviceHandle && off > maxCardSize-int64(n) && s.inVMC(f.Name()) {
		logger().Warn("refusing to write past the largest memory card", "path", f.Name(), "offset", off)
		return udpfs.Errno(-udpfs.EFBIG)
	}
	return nil
}

func syncObj(f *fileHandle) error {
	if sy, ok := f.obj.(interface{ Sync() error }); ok {
		return sy.Sync()
	}
	return nil
}

// CheckSectors validates a BREAD (write false) or BWRITE (write true) range.
// The start can't be negative or overflow a byte offset, and a write has to
// fit inside the image as it is: block writes never grow or wrap a file.
func (s *Backend) CheckSectors(handle int32, sector int64, count int, write bool) error {
	f := s.getFile(handle)
	if f == nil {
		return os.ErrInvalid
	}
	ss := int64(s.SectorSize(handle))
	if sector < 0 || count < 0 || sector > math.MaxInt64/ss-int64(count) {
		return udpfs.Errno(-udpfs.EINVAL)
	}
	if !write {
		return nil
	}
	var total int64
	if handle == udpfs.BlockDeviceHandle && s.bdHandle != nil {
		total = s.bdHandle.totalSectorCount
	} else {
		st, err := f.Stat()
		if err != nil {
			return err
		}
		total = st.Size() / ss
	}
	if sector > total || int64(count) > total-sector {
		return udpfs.Errno(-udpfs.EINVAL)
	}
	return nil
}

// SectorSize is the BREAD/BWRITE sector size for handle: the configured size
// for the block device (handle 0), 512 for files.
func (s *Backend) SectorSize(handle int32) int {
	if handle == udpfs.BlockDeviceHandle {
		return s.sectorSize
	}
	return 512
}
