package fs

import (
	"errors"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"time"

	"github.com/pcm720/udpfsd/internal/fs/compression"
	"github.com/pcm720/udpfsd/internal/fs/interfaces"
	"github.com/pcm720/udpfsd/udpfs"
)

func (s *Backend) Open(path string, flag int, isDir bool) (handle int32, stat udpfs.StatInfo, err error) {
	name, target, _ := strings.Cut(strings.TrimLeft(strings.ReplaceAll(path, "\\", "/"), "/"), "/")
	if name == CardsPath {
		return s.openCards(target, flag, isDir)
	}
	checksum := name == ChecksumPath
	if checksum {
		if flag != os.O_RDONLY || isDir {
			s.stats.openRefused.Add(1)
			return 0, stat, os.ErrPermission
		}
		path = target
	}

	fullPath, ok := s.resolvePath(path)
	if !ok {
		return 0, udpfs.StatInfo{}, os.ErrNotExist
	}

	open, fileReadOnly := s.getFileState(fullPath)
	wantWrite := (flag & (os.O_WRONLY | os.O_RDWR)) != 0
	openForWriting := open && !fileReadOnly

	if wantWrite && (s.readOnly || open) {
		logger().Warn("refusing to open for writing: already open, or the share is read-only", "path", s.rel(fullPath))
		s.stats.openRefused.Add(1)
		return 0, udpfs.StatInfo{}, os.ErrPermission
	}
	// Creating or truncating changes the share too, whatever the access mode
	if (wantWrite || flag&(os.O_CREATE|os.O_TRUNC|os.O_APPEND) != 0) && !isDir && !s.canWrite(fullPath) {
		logger().Warn("refusing to open for writing: not in a writable folder", "path", s.rel(fullPath))
		s.stats.openRefused.Add(1)
		return 0, udpfs.StatInfo{}, os.ErrPermission
	}
	if !wantWrite && openForWriting {
		logger().Warn("refusing to open for reading: already open for writing", "path", s.rel(fullPath))
		s.stats.openRefused.Add(1)
		return 0, udpfs.StatInfo{}, os.ErrPermission
	}

	//
	// Handle directory path
	//

	if isDir {
		entries, err := s.readDir(fullPath)
		if err != nil {
			return 0, udpfs.StatInfo{}, err
		}
		handle := s.allocHandle(&dirHandle{entries: entries, dirPath: fullPath})
		if handle < 0 {
			return handle, udpfs.StatInfo{}, nil
		}
		st, _ := s.root.Stat(s.rel(fullPath))
		return handle, udpfs.StatInfoFromFile(st), nil
	}

	//
	// Handle files
	//

	info, statErr := s.root.Stat(s.rel(fullPath))
	exists := statErr == nil
	created := false
	if errors.Is(statErr, os.ErrNotExist) && s.createGameCard(fullPath) {
		info, statErr = s.root.Stat(s.rel(fullPath))
		exists, created = statErr == nil, true
	}

	src := readSource{path: fullPath}
	if image, ok := s.imagePath(fullPath); !exists && ok {
		info, statErr = s.root.Stat(s.rel(image))
		src = readSource{path: image, compressed: statErr == nil}
	}
	if checksum {
		if statErr != nil {
			return 0, stat, os.ErrNotExist
		}
		if !info.Mode().IsRegular() {
			return 0, stat, os.ErrInvalid
		}
		f, err := s.openChecksum(src, info, fullPath)
		if err != nil {
			return 0, stat, err
		}
		return s.registerFile(f, true)
	}
	if src.compressed || (exists && flag == os.O_RDONLY) {
		f, err := s.openReadOnly(src)
		if err == nil {
			h, st, err := s.registerFile(f, true)
			if fh := s.getFile(h); fh != nil {
				fh.source = src.path
				if src.compressed {
					fh.image = info
				}
			}
			return h, st, err
		}
		if !src.compressed || flag&os.O_CREATE == 0 {
			return 0, stat, err
		}
	}

	//
	// Handle plain file
	//
	if !exists && ((flag & os.O_CREATE) == 0) {
		// If file doesn't exist and O_CREATE is not set, fail
		return 0, udpfs.StatInfo{}, os.ErrNotExist
	}
	if (flag&os.O_CREATE) != 0 && s.canModify(fullPath) {
		// Ensure directory structure exists
		dir := filepath.Dir(fullPath)
		s.root.MkdirAll(s.rel(dir), 0755)
	}

	if exists && !created && wantWrite && s.vmcHistory > 0 && s.inVMC(fullPath) {
		s.snapshotVMC(fullPath, time.Now())
	}

	f, err := s.root.OpenFile(s.rel(fullPath), flag, 0644)
	if err != nil {
		logger().Warn("open failed", "path", s.rel(fullPath), "flag", flag, "err", err)
		return 0, udpfs.StatInfo{}, err
	}

	return s.registerFile(f, !wantWrite)
}

// imagePath returns the compressed image that hostPath, a <name>.<ext>.iso
// path, is the decompressed view of. ok is false for any other path.
func (s *Backend) imagePath(hostPath string) (string, bool) {
	if !s.enableCompression || !strings.EqualFold(filepath.Ext(hostPath), ".iso") {
		return "", false
	}
	image := strings.TrimSuffix(hostPath, filepath.Ext(hostPath))
	return image, slices.Contains(compression.GetSupportedExtensions(), strings.ToLower(filepath.Ext(image)))
}

// imageStat is the GETSTAT answer for the decompressed view of an image.
func (s *Backend) imageStat(image string) (udpfs.StatInfo, error) {
	f, err := s.root.OpenFile(s.rel(image), os.O_RDONLY, 0)
	if err != nil {
		return udpfs.StatInfo{}, err
	}
	defer f.Close()
	st := compression.GetStatFile(f, image)
	if st == nil {
		return udpfs.StatInfo{}, os.ErrNotExist
	}
	return udpfs.StatInfoFromFile(st), nil
}

type readSource struct {
	path       string
	compressed bool
}

func (s *Backend) openReadOnly(src readSource) (interfaces.FileObject, error) {
	f, err := s.root.OpenFile(s.rel(src.path), os.O_RDONLY, 0)
	if err != nil {
		return nil, err
	}
	if !src.compressed {
		return f, nil
	}
	logger().Info("decompressing", "path", s.rel(src.path))
	wrapper := compression.OpenFile(f, src.path, s.compressionCacheSize)
	if wrapper == nil {
		return nil, os.ErrNotExist
	}
	return wrapper, nil
}

func (s *Backend) registerFile(f interfaces.FileObject, readOnly bool) (int32, udpfs.StatInfo, error) {
	handle := s.allocHandle(s.newFileHandle(f, readOnly))
	if handle < 0 {
		f.Close()
		return handle, udpfs.StatInfo{}, nil
	}

	st, _ := f.Stat()
	return handle, udpfs.StatInfoFromFile(st), nil
}

func (s *Backend) Close(handle int32) error {
	if f := s.getFile(handle); f != nil {
		if u, ok := f.obj.(*cardUpload); ok {
			err := s.commitCard(u)
			s.freeHandle(handle)
			return err
		}
	}
	return s.Discard(handle)
}

// Discard closes a handle its client didn't close. An uploaded card is dropped:
// the one it would replace may have newer saves by now.
func (s *Backend) Discard(handle int32) error {
	if ok := s.freeHandle(handle); !ok {
		return os.ErrInvalid
	}
	return nil
}

func (s *Backend) Read(handle int32, size uint32, readBuffer []byte) (int32, []byte, error) {
	f := s.getFile(handle)
	if f == nil {
		return 0, nil, os.ErrInvalid
	}
	if uint64(size) > uint64(len(readBuffer)) {
		return 0, nil, udpfs.Errno(-udpfs.EINVAL)
	}
	f.Lock()
	defer f.Unlock()

	read, err := f.Read(readBuffer[:size])
	if err != nil && err != os.ErrClosed && err != io.EOF {
		logger().Warn("read failed", "path", f.Name(), "err", err)
		return 0, nil, err
	}
	return int32(read), readBuffer[:read], nil
}

func (s *Backend) WriteStart(handle int32) error {
	f := s.getFile(handle)
	if f == nil {
		return os.ErrInvalid
	}
	f.Lock()
	defer f.Unlock()

	if !f.canWrite() {
		return os.ErrPermission
	}
	f.wr.reset()
	return nil
}

func (s *Backend) WriteChunk(handle int32, chunkNr, chunkSize, totalChunks uint16, chunk []byte) (done bool, err error) {
	f := s.getFile(handle)
	if f == nil {
		return false, os.ErrInvalid
	}
	f.Lock()
	defer f.Unlock()

	if chunkNr != f.wr.receivedChunks {
		return false, nil
	}
	// The first chunk fixes the chunk count, and the transaction can't grow
	// past MaxWriteTransaction.
	if chunkNr == 0 {
		f.wr.totalChunks = totalChunks
	} else if totalChunks != f.wr.totalChunks {
		f.wr.reset()
		return false, udpfs.Errno(-udpfs.EINVAL)
	}
	if int(chunkSize) != len(chunk) {
		f.wr.reset()
		return false, udpfs.Errno(-udpfs.EINVAL)
	}
	if len(f.wr.dataBuffer)+len(chunk) > MaxWriteTransaction ||
		(f.wr.budget != nil && f.wr.budget.Load()+int64(len(chunk)) > MaxBufferedWrites) {
		f.wr.reset()
		return false, udpfs.Errno(-udpfs.EFBIG)
	}
	f.wr.dataBuffer = append(f.wr.dataBuffer, chunk...)
	if f.wr.budget != nil {
		f.wr.budget.Add(int64(len(chunk)))
	}
	f.wr.receivedChunks++
	return f.wr.receivedChunks >= f.wr.totalChunks, nil
}

// CompleteWrite completes the current write (regular or block). Returns bytes written for regular, 0 for block on success.
func (s *Backend) CompleteWrite(handle int32) (n int32, err error) {
	f := s.getFile(handle)
	if f == nil {
		return 0, os.ErrInvalid
	}
	f.Lock()
	defer f.Unlock()

	sectorSize := s.sectorSize
	if handle != udpfs.BlockDeviceHandle {
		sectorSize = 512
	}
	data := f.wr.dataBuffer
	defer f.wr.reset()

	if f.wr.blockWrite {
		if len(data) != int(f.wr.sectorCount)*sectorSize {
			return 0, udpfs.Errno(-udpfs.EINVAL)
		}
		_, err := f.Seek(f.wr.sectorNumber*int64(sectorSize), 0)
		if err != nil {
			return 0, err
		}
		_, err = f.Write(data)
		if err != nil {
			logger().Warn("write failed", "path", f.Name(), "err", err)
			return 0, err
		}
		return 0, nil
	}
	if f.Write == nil {
		return -9, nil
	}
	written, err := f.Write(data)
	if err != nil {
		logger().Warn("write failed", "path", f.Name(), "err", err)
		return 0, err
	}
	return int32(written), nil
}

func (s *Backend) Lseek(handle int32, offset int64, whence int) (position int64, err error) {
	f := s.getFile(handle)
	if f == nil {
		return -1, nil
	}
	f.Lock()
	defer f.Unlock()
	return f.Seek(offset, whence)
}

func (s *Backend) Dread(handle int32) (ok bool, name string, stat udpfs.StatInfo, err error) {
	d := s.getDir(handle)
	if d == nil {
		return false, "", udpfs.StatInfo{}, os.ErrInvalid
	}
	d.Lock()
	defer d.Unlock()

	// Entries that can't be stat'ed (or images refused by the root, such as
	// a symlink out of it) are skipped rather than ending the listing.
	for d.index < len(d.entries) {
		entry := d.entries[d.index]
		d.index++

		info, err := entry.Info()
		// Info describes a symlink itself. When they are followed, list what
		// GETSTAT and OPEN will find.
		if s.followSymlinks && entry.Type()&os.ModeSymlink != 0 {
			info, err = s.root.Stat(s.rel(filepath.Join(d.dirPath, entry.Name())))
		}
		if err != nil {
			continue
		}
		name := entry.Name()
		// If compression is enabled and file has one of supported compressed ISO extensions, append .iso
		if s.enableCompression && slices.Contains(compression.GetSupportedExtensions(), strings.ToLower(filepath.Ext(name))) {
			entryPath := filepath.Join(d.dirPath, name)
			var cst os.FileInfo
			if cf, err := s.root.OpenFile(s.rel(entryPath), os.O_RDONLY, 0); err == nil {
				cst = compression.GetStatFile(cf, entryPath)
				cf.Close()
			}
			if cst == nil {
				continue
			}
			return true, name + ".iso", udpfs.StatInfoFromFile(cst), nil
		}
		return true, name, udpfs.StatInfoFromFile(info), nil
	}
	return false, "", udpfs.StatInfo{}, nil
}

func (s *Backend) Getstat(path string) (stat udpfs.StatInfo, err error) {
	if path == "" {
		if s.bdHandle != nil {
			totalBytes := int64(s.bdHandle.totalSectorCount) * int64(s.sectorSize)
			st := udpfs.StatInfo{}
			st.Size = uint32(totalBytes & 0xFFFFFFFF)
			st.Hisize = uint32(totalBytes >> 32)
			return st, nil
		}
	}

	resolved, ok := s.resolvePath(path)
	if !ok {
		return stat, os.ErrInvalid
	}

	f := s.getFileByPath(resolved)
	if f == nil {
		st, err := s.root.Stat(s.rel(resolved))
		if image, ok := s.imagePath(resolved); ok && errors.Is(err, os.ErrNotExist) {
			return s.imageStat(image)
		}
		if err != nil {
			return stat, err
		}
		return udpfs.StatInfoFromFile(st), nil
	}
	f.Lock()
	defer f.Unlock()

	st, err := f.Stat()
	if err != nil {
		return stat, err
	}
	return udpfs.StatInfoFromFile(st), nil
}

func (s *Backend) Mkdir(path string) error {
	resolved, ok := s.resolvePath(path)
	if !ok || !s.canMakeFolder(resolved) {
		return os.ErrPermission
	}
	if err := s.root.Mkdir(s.rel(resolved), 0755); err != nil && !errors.Is(err, os.ErrExist) {
		return err
	}
	return nil
}

func (s *Backend) Remove(path string) error {
	resolved, ok := s.resolvePath(path)
	if !ok || !s.canModify(resolved) {
		return os.ErrPermission
	}
	return s.root.Remove(s.rel(resolved))
}

func (s *Backend) Rmdir(path string) error {
	resolved, ok := s.resolvePath(path)
	if !ok || !s.canModify(resolved) {
		return os.ErrPermission
	}
	return s.root.Remove(s.rel(resolved))
}

func (s *Backend) Bread(handle int32, sectorNr int64, sectorCount uint16, readBuffer []byte) ([]byte, error) {
	f := s.getFile(handle)
	if f == nil {
		return nil, os.ErrInvalid
	}
	f.Lock()
	defer f.Unlock()

	sectorSize := s.sectorSize
	if handle != udpfs.BlockDeviceHandle {
		sectorSize = 512
	}

	readSize := int64(sectorCount) * int64(sectorSize)
	if sectorSize <= 0 || readSize > int64(len(readBuffer)) {
		return nil, udpfs.Errno(-udpfs.EINVAL)
	}
	if err := s.CheckSectors(handle, sectorNr, int(sectorCount), false); err != nil {
		return nil, err
	}
	_, err := f.Seek(sectorNr*int64(sectorSize), io.SeekStart)
	if err != nil {
		return nil, err
	}

	n, err := f.Read(readBuffer[:readSize])
	if err != nil && err != io.EOF {
		logger().Warn("read failed", "path", f.Name(), "err", err)
		return nil, err
	}
	readBuffer = readBuffer[:n]
	return readBuffer, nil
}

func (s *Backend) BwriteStart(handle int32, sectorNr int64, sectorCount uint16) error {
	f := s.getFile(handle)
	if f == nil {
		return os.ErrInvalid
	}
	f.Lock()
	defer f.Unlock()

	if !f.canWrite() {
		return os.ErrPermission
	}
	if err := s.CheckSectors(handle, sectorNr, int(sectorCount), true); err != nil {
		return err
	}
	f.wr.reset()
	f.wr.blockWrite = true
	f.wr.sectorNumber = sectorNr
	f.wr.sectorCount = sectorCount
	return nil
}
