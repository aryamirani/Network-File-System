# Network File System (NFS)

A distributed file system implementation with client-server architecture, featuring a Name Server for metadata management and Storage Servers for actual file storage.

## Building the Project

```bash
make clean
make
```

## Running the System

Start the components in the following order in separate terminals:

### Terminal 1: Name Server
```bash
make run-nm
```

### Terminal 2: Storage Server
```bash
make run-ss
```

### Terminal 3: Client (User 1)
```bash
make run-client
```

### Terminal 4: Client (User 2) - Optional
```bash
make run-client
```

## Core Features Implemented

### File Operations
- **CREATE** `<filename>` - Create a new file
- **DELETE** `<filename>` - Delete a file or folder
- **READ** `<filename>` - Read and display file contents
- **WRITE** `<filename>` `<sentence_index>` - Write to a specific sentence with word-level granularity
- **INFO** `<filename>` - Display file metadata (owner, size, timestamps, access list)
- **COPY** `<source>` `<destination>` - Copy a file
- **VIEW** `[-a] [-l]` - List files (use -a for all files, -l for detailed view)

### Sentence and Word-Level Operations
- **STREAM** `<filename>` - Stream file content word by word
- **WRITE** - Interactive word-level editing with sentence locking
  - Stage 1: Lock a sentence with `WRITE <filename> <sentence_index>`
    - Sentences are indexed starting from 0
    - File is split by delimiters: `.`, `!`, `?`
  - Stage 2: Apply word-level updates
    - Format: `<word_index> <content>`
    - Word indices start at 0 (use 0 for empty sentence or to insert at beginning)
    - Content can include multiple words and sentence delimiters
    - Sentences are re-parsed after each update
    - Type `ETIRW` when done to commit changes
  - Example:
    ```
    WRITE myfile.txt 0
    0 Hello world. This is a test.
    ETIRW
    ```
  
- **UNDO** `<filename>` - Revert last write operation

### Access Control & Permissions
- **ADDACCESS** `[-R|-W]` `<filename>` `<username>` - Grant read (-R) or write (-W) access
- **REMACCESS** `<filename>` `<username>` - Revoke user access
- **REQUESTACCESS** `<filename>` - Request access to a file from the owner
- **VIEWREQUESTS** - View pending access requests for your files
- **APPROVEREQUEST** `<filename>` `<username>` - Approve an access request
- **DENYREQUEST** `<filename>` `<username>` - Deny an access request

### Multi-Client & Concurrency
- **Sentence-Level Locking** - Automatic lock acquisition and release for concurrent writes
- **Multiple Clients** - Support for multiple simultaneous users
- **User Authentication** - Username-based access control

### Process Execution
- **EXEC** `<command>` - Execute shell commands on the storage server

## Bonus Features Implemented

### [10] Hierarchical Folder Structure
- **CREATEFOLDER** `<foldername>` - Create folders and nested subfolders
- **MOVE** `<filename>` `<foldername>` - Move files into folders
- **VIEWFOLDER** `<foldername>` - List contents of a folder
- Supports nested directory structures (e.g., `folder1/folder2/folder3`)
- Directory traversal protection

### [15] Checkpoints
- **CHECKPOINT** `<filename>` `<tag>` - Create a named checkpoint/snapshot
- **VIEWCHECKPOINT** `<filename>` `<tag>` - View checkpoint contents
- **REVERT** `<filename>` `<tag>` - Restore file to a checkpoint state
- **LISTCHECKPOINTS** `<filename>` - List all checkpoints for a file
- Checkpoint metadata includes timestamp and creator information
- Stored in `data/checkpoints/` directory

### [5] Access Request System
- Users can request access to files they don't own
- Owners receive notifications via **VIEWREQUESTS**
- Owners can approve or deny requests
- Approved access is reflected in file metadata and INFO command
- Persistent storage of access requests

## System Architecture

### Components
1. **Name Server (NM)** - Central metadata manager and coordinator
   - Port: 5000
   - Manages file registry and access control lists
   - Handles client authentication and routing
   - Coordinates sentence-level locks
   
2. **Storage Server (SS)** - File storage and operations
   - Client Port: 7000
   - NM Port: 6000
   - Stores actual file content and metadata
   - Performs file operations
   - Manages local ACL and checkpoints

3. **Client** - User interface
   - Interactive command-line interface
   - Connects to Name Server for coordination
   - Connects to Storage Server for file operations

### Data Persistence
- **File Registry** - `data/file_registry.txt` - Tracks all files and metadata
- **ACL Registry** - `data/acl_registry.txt` - Access control lists
- **File Storage** - `data/files/` - Actual file contents
- **Metadata** - `data/metadata/` - Per-file metadata
- **Checkpoints** - `data/checkpoints/` - File snapshots
- **Undo History** - `data/undo/` - Previous file versions
- **Logs** - `logs/` - System logs for debugging

### Logging
All components generate detailed logs:
- `logs/NAME_SERVER.log` - Name Server operations
- `logs/STORAGE_SERVER.log` - Storage Server operations
- `logs/COMMON.log` - Common operations

## Advanced Features

### Word-Level Granularity
The WRITE command supports fine-grained editing:
- Insert words at specific positions in a sentence
- Multi-word insertions in a single operation
- Automatic sentence boundary detection
- Preserves existing content while editing

### Sentence Parsing
- Automatic detection of sentence boundaries (., !, ?)
- Dynamic sentence count tracking
- Support for appending new sentences

### Access Control
- **Owner-based permissions** - File creators have full control
- **Read/Write permissions** - Granular access levels
- **ACL (Access Control List)** - Per-file permission tracking
- **Permission inheritance** - Maintained across operations
- **INFO command** - Shows all users with access and their permission levels

### Error Handling
- Comprehensive error codes and messages
- Graceful handling of concurrent operations
- File locking prevents race conditions
- Validation of user input and parameters

## Implementation Details

### Locking Mechanism
- Sentence-level locks for concurrent WRITE operations
- Locks are managed by the Name Server
- Automatic lock acquisition and release
- Prevents conflicts during multi-user editing
- Lock timeout and release on client disconnect

### File Operations Flow
1. Client sends request to Name Server
2. Name Server validates permissions and file existence
3. Name Server provides Storage Server connection details
4. Client connects directly to Storage Server for operations
5. Storage Server performs operation and updates metadata
6. Changes are persisted to disk

### Metadata Tracking
Each file maintains:
- Owner information
- Creation, modification, and access timestamps
- Last accessed by user
- Word and character counts
- Storage Server assignment
- Access Control List (ACL)

## Clean Build
To clean all build artifacts and data:
```bash
make clean  # Removes binaries, objects, data files, and clears logs
```

This will:
- Remove compiled binaries and object files
- Clear all files in `data/files/` and `data/metadata/`
- Empty `data/file_registry.txt` and `data/acl_registry.txt`
- Truncate all log files (keeps the files but empties them)

## Technical Specifications

### Supported Features
- ✅ Multi-client support with concurrent operations
- ✅ Sentence and word-level file editing
- ✅ Access control and permissions
- ✅ File metadata tracking
- ✅ Hierarchical folder structures
- ✅ Checkpoint/snapshot system
- ✅ Access request workflow
- ✅ Undo functionality
- ✅ Process execution
- ✅ Comprehensive logging

### System Limits
- Maximum filename length: 256 characters
- Maximum username length: 64 characters
- Buffer size: 8192 bytes
- Maximum sentences per file: 1000
- Maximum words per sentence: 500
- Maximum ACL entries per file: 50

## Error Messages
The system provides detailed error messages for:
- File not found
- Permission denied
- Invalid parameters
- Storage server unavailable
- File locked by another user
- Invalid sentence or word index
- And more...

## Notes
- All timestamps are in local time
- File paths are relative to the storage server's `data/files/` directory
- Username is case-sensitive
- The system uses sentence delimiters: `.`, `!`, `?`
- Empty sentences are automatically filtered out
- Write operations require valid word indices (0 to word_count)
