package fs

import (
	"errors"
	"io"
	"os"
	"sync"
	"sync/atomic"

	"github.com/pcm720/udpfsd/internal/fs/interfaces"
	"github.com/pcm720/udpfsd/udpfs"
)

// handle is either a file or a directory.
type handle interface {
	io.Closer
}

type blockDeviceHandle struct {
	*fileHandle
	totalSectorCount int64
}

type fileHandle struct {
	obj     interfaces.FileObject
	Name    func() string
	Read    func(p []byte) (n int, err error)
	Write   func(p []byte) (n int, err error)
	Seek    func(offset int64, whence int) (int64, error)
	Stat    func() (os.FileInfo, error)
	closeFn func() error

	wr writeState
	sync.Mutex

	readOnly bool
	replaced atomic.Bool // the card at this path is another file now
	source   string      // the file on disk that Preload reads ("" = none)
	image    os.FileInfo // the compressed image as opened (nil = not one)
}

// canWrite reports whether writes to f go anywhere.
func (f *fileHandle) canWrite() bool { return !f.readOnly && !f.replaced.Load() }

// MaxWriteTransaction caps the bytes buffered for one v1 WRITE_REQ or
// BWRITE_REQ, and MaxBufferedWrites the bytes buffered by unfinished writes
// on all handles together.
const (
	MaxWriteTransaction = udpfs.MaxWriteTransaction
	MaxBufferedWrites   = 16 << 20
)

type writeState struct {
	dataBuffer     []byte
	sectorNumber   int64
	sectorCount    uint16
	totalChunks    uint16
	receivedChunks uint16
	blockWrite     bool
	budget         *atomic.Int64 // Backend.writeBuffered
}

// reset drops any buffered write and returns its bytes to the budget.
func (w *writeState) reset() {
	if w.budget != nil {
		w.budget.Add(-int64(len(w.dataBuffer)))
	}
	*w = writeState{budget: w.budget}
}

func (f *fileHandle) Close() error {
	f.wr.reset()
	if f.closeFn != nil {
		return f.closeFn()
	}
	return nil
}

type dirHandle struct {
	dirPath string
	entries []os.DirEntry
	index   int
	sync.Mutex
}

func (d *dirHandle) Close() error { return nil }

// slot maps an external handle (1..maxHandles, 0 is the block device) to its
// table index. ok is false for anything out of range, so malformed requests
// never index outside the table.
func slot(handle int32) (int, bool) {
	if handle < 1 || handle > maxHandles {
		return 0, false
	}
	return int(handle - 1), true
}

// allocHandle takes the next free slot after the last one allocated
// (round robin), so a just-closed handle number is not handed out again
// at once and a stale number held by a client is unlikely to hit a newer
// file.
func (s *Backend) allocHandle(h handle) int32 {
	s.Lock()
	defer s.Unlock()
	for n := 0; n < int(maxHandles); n++ {
		i := (s.nextSlot + n) % int(maxHandles)
		if s.handles[i] == nil {
			s.handles[i] = h
			s.nextSlot = (i + 1) % int(maxHandles)
			// Handle 0 is reserved for block device, so our external handles start with 1
			return int32(i + 1)
		}
	}
	// Never take one that is in use: its session could then write to the new
	// file. The server closes handles when their sessions expire.
	logger().Warn("no free handles left")
	return -udpfs.EMFILE
}

// freeHandle closes handle. It reports false for a handle that is out of
// range or not open.
func (s *Backend) freeHandle(handle int32) bool {
	if handle == udpfs.BlockDeviceHandle {
		// Block device is opened for server lifetime
		return true
	}
	i, ok := slot(handle)
	if !ok {
		return false
	}
	s.Lock()
	defer s.Unlock()
	if h := s.handles[i]; h != nil {
		h.Close()
		s.handles[i] = nil
		return true
	}
	return false
}

// IsOpen reports whether handle refers to an open file or directory (the
// block device handle counts as open when a block device is configured).
func (s *Backend) IsOpen(handle int32) bool {
	if handle == udpfs.BlockDeviceHandle {
		return s.bdHandle != nil
	}
	i, ok := slot(handle)
	if !ok {
		return false
	}
	s.Lock()
	defer s.Unlock()
	return s.handles[i] != nil
}

func (s *Backend) getFile(handle int32) *fileHandle {
	if handle < 0 {
		return nil
	}

	if handle == udpfs.BlockDeviceHandle {
		if s.bdHandle == nil {
			return nil
		}
		return s.bdHandle.fileHandle
	}
	i, ok := slot(handle)
	if !ok {
		return nil
	}
	s.Lock()
	defer s.Unlock()
	fh, ok := s.handles[i].(*fileHandle)
	if !ok || fh == nil {
		return nil
	}
	return fh
}

func (s *Backend) getFileByPath(hostPath string) *fileHandle {
	s.Lock()
	defer s.Unlock()

	for _, f := range s.handles {
		if fh, ok := f.(*fileHandle); ok {
			if fh.Name() == hostPath && !fh.replaced.Load() {
				return fh
			}
		}
	}
	return nil
}

// getFileState returns whether the file at hostPath is currently open, and if so whether for writing.
func (s *Backend) getFileState(hostPath string) (open bool, readOnly bool) {
	s.Lock()
	defer s.Unlock()

	for _, f := range s.handles {
		if fh, ok := f.(*fileHandle); ok && fh.Name() == hostPath && !fh.replaced.Load() {
			return true, fh.readOnly
		}
	}
	return false, true
}

func (s *Backend) getDir(handle int32) *dirHandle {
	i, ok := slot(handle)
	if !ok {
		return nil
	}
	s.Lock()
	defer s.Unlock()
	dh, ok := s.handles[i].(*dirHandle)
	if !ok || dh == nil {
		return nil
	}
	return dh
}

func (s *Backend) newFileHandle(f interfaces.FileObject, readOnly bool) handle {
	return &fileHandle{
		obj:      f,
		Read:     f.Read,
		Write:    f.Write,
		Seek:     f.Seek,
		Name:     f.Name,
		Stat:     f.Stat,
		closeFn:  f.Close,
		readOnly: readOnly,
		wr:       writeState{budget: &s.writeBuffered},
	}
}

// HandleStat is the stat of the file handle has open, which may be an older
// one than the file now at its path.
func (s *Backend) HandleStat(handle int32) (udpfs.StatInfo, error) {
	f := s.getFile(handle)
	if f == nil {
		return udpfs.StatInfo{}, os.ErrInvalid
	}
	f.Lock()
	defer f.Unlock()
	st, err := f.Stat()
	if err != nil {
		return udpfs.StatInfo{}, err
	}
	return udpfs.StatInfoFromFile(st), nil
}

// HandleIsCurrent reports whether handle, opened on clientPath, still refers
// to the file now at that path. A file replaced on disk (a new file renamed
// over it) leaves an open handle on the old one, and a new open must not get
// that handle. False when the path is gone or now names another file. A
// compressed image is also not current once it was rewritten in place, since
// the handle has the old block offsets. True when it cannot tell.
func (s *Backend) HandleIsCurrent(handle int32, clientPath string) bool {
	f := s.getFile(handle)
	if f == nil {
		return false
	}
	// A generated file must be checked against its source on every open.
	if _, ok := f.obj.(*memoryFile); ok {
		return false
	}
	resolved, ok := s.resolvePath(clientPath)
	if !ok {
		return false
	}
	now, err := s.root.Stat(s.rel(resolved))
	if image, ok := s.imagePath(resolved); ok && f.image != nil && errors.Is(err, os.ErrNotExist) {
		now, err = s.root.Stat(s.rel(image))
	}
	if err != nil {
		return false
	}
	if f.image != nil {
		return os.SameFile(f.image, now) && f.image.Size() == now.Size() && f.image.ModTime().Equal(now.ModTime())
	}
	f.Lock()
	held, err := f.Stat()
	f.Unlock()
	if err != nil {
		return true
	}
	if _, isFile := f.obj.(*os.File); !isFile {
		return true
	}
	return os.SameFile(held, now)
}
