# 📘 SimpleDrop Cloud Storage System  
### Phase 1 + Phase 2 – Complete Detailed Guide (Beginner-Friendly)

---

## 🧠 What is SimpleDrop?

**SimpleDrop** is a basic cloud storage system built in **C language**.
It allows users to:
- Create accounts (SIGNUP)
- Log in (LOGIN)
- Upload files (UPLOAD)
- List uploaded files (LIST)
- Download files (DOWNLOAD)
- Delete files (DELETE)
- View quota (QUOTA)
- Quit safely (QUIT)

It supports **multiple users**, and in **Phase 2**, it adds support for **multiple clients at the same time**, meaning several people can connect and use the system together without errors or crashes.

---

## 📁 Project Folder Structure

Your project folder should look like this:

OSProject/
├── server.c # Main C program
├── Makefile # Build instructions
├── simpledrop.db # SQLite database (auto-created)
├── store/ # Folder where uploaded files are stored
├── test.sh # Concurrency testing script
└── README.md # This documentation file


---

## ⚙️ Requirements

Install the required packages before running:

```bash
sudo apt update
sudo apt install gcc make telnet sqlite3 valgrind -y

Explanation of tools:

    gcc → Compiler for C programs

    make → Builds the project automatically using Makefile

    telnet → Used as a simple client to connect to the server

    sqlite3 → Manages user login database (used in Phase 2)

    valgrind → Detects memory leaks

🧩 PHASE 1 – Basic Server Implementation
🏗️ Step 1: Build the Server

Go to your project folder and compile:

cd /home/nalexus/OSProject
make clean
make

If successful, a new executable named server will appear.
🚀 Step 2: Start the Server

Run the server:

./server 9000

You should see:

Server listening on port 9000

💬 Step 3: Connect to Server (Client Side)

In a new terminal window, connect using telnet:

telnet localhost 9000

Expected:

Welcome to SimpleDrop Phase1
Use SIGNUP or LOGIN

🧩 Step 4: Commands in Phase 1
🆕 SIGNUP

Create a new user account.

SIGNUP <username> <password>

Example:

SIGNUP alice 1234

Output:

SIGNUP_OK

🔑 LOGIN

Log in to your account.

LOGIN <username> <password>

Example:

LOGIN alice 1234

Output:

LOGIN_OK

⬆️ UPLOAD

Upload a file to your account.

UPLOAD <filename>
<file contents>
EOF

Example:

UPLOAD notes.txt
These are Alice’s notes.
EOF

Response:

READY_FOR_DATA
UPLOAD_DONE

📂 LIST

List all uploaded files.

LIST

Response:

notes.txt
END_LIST

⬇️ DOWNLOAD

Download an existing file.

DOWNLOAD <filename>

Example:

DOWNLOAD notes.txt

Output:

These are Alice’s notes.
EOF

❌ DELETE

Delete a file from your account.

DELETE <filename>

Example:

DELETE notes.txt

Response:

DELETE_OK

🚪 QUIT

Safely close the connection.

QUIT

Response:

BYE
Connection closed by foreign host.

💾 File Storage Location

Files are stored inside the store/ folder.
Each user has their own personal folder:

store/alice/
store/bob/

🧮 Quota Command

Each user gets 10 MB storage limit.
You can check it using:

QUOTA

Response:

USED: 1024 / 10485760 bytes

🧩 PHASE 2 – Concurrency, Database, and Robustness
🎯 Objective

Phase 2 improves the Phase 1 system by adding:

    SQLite database for user accounts

    Multiple concurrent clients (threads)

    Worker threads for handling tasks

    Thread safety using mutexes

    Graceful shutdown with Ctrl+C

    Memory and race detection via Valgrind and ThreadSanitizer

⚙️ Step 1: Compile with Database Support

Rebuild your program:

make clean
make

🚀 Step 2: Run the Server (Phase 2)

Start the server on port 9050:

./server 9050

Expected:

Server listening on port 9050

💬 Step 3: Connect to Server

Open another terminal:

telnet localhost 9050

If successful, you’ll see:

Welcome to SimpleDrop Phase2
Use SIGNUP or LOGIN

🧩 Step 4: Commands (Same as Phase 1)
Command	Description	Example
SIGNUP	Create a new user	SIGNUP alice 1234
LOGIN	Log in to existing account	LOGIN alice 1234
UPLOAD	Upload a file	UPLOAD file.txt
LIST	View all uploaded files	LIST
DOWNLOAD	Retrieve a file	DOWNLOAD file.txt
DELETE	Delete file	DELETE file.txt
QUOTA	Check storage usage	QUOTA
QUIT	Exit session	QUIT
💾 Database (SQLite)

The database simpledrop.db automatically stores user info.

To view it manually:

sqlite3 simpledrop.db
.tables
SELECT * FROM users;
SELECT * FROM login_log;
.exit

🧵 Concurrency Details

    The server uses pthread for handling multiple users.

    Each new connection = 1 client thread.

    Worker threads handle file operations asynchronously.

    Mutex locks prevent data corruption if multiple users modify files simultaneously.

    The server can handle multiple logins for the same user safely.

🧪 Testing with test.sh

You can run the provided test script to simulate multiple users connecting at once.

chmod +x test.sh
./test.sh

It will:

    Start the server

    Connect 3 users (alice, bob, charlie)

    Upload, list, and download files

    Print the logs for all users

🧰 Memory Leak Test (Valgrind)

Check for memory leaks:

valgrind --leak-check=full --show-leak-kinds=all ./server 9050

Expected output:

LEAK SUMMARY:
   definitely lost: 0 bytes in 0 blocks

If you see 0 bytes lost, it means your program has no memory leaks ✅.
🧵 Race Condition Test (ThreadSanitizer)

Compile with sanitizer enabled:

make clean
make CFLAGS="-fsanitize=thread -g -O0"
./server 9050

Then connect with multiple telnet clients.
If you see no race warnings, your concurrency is safe ✅.
🧩 Clean Shutdown

To stop the server safely:

Ctrl + C

You’ll see:

Server shutdown.

This ensures all threads are closed and memory freed.
📜 Example Full Session

$ ./server 9050
Server listening on port 9050

Now in another terminal:

$ telnet localhost 9050
Welcome to SimpleDrop Phase2
Use SIGNUP or LOGIN
SIGNUP alice 1234
SIGNUP_OK
LOGIN alice 1234
LOGIN_OK
UPLOAD hello.txt
Hello from Alice!
EOF
READY_FOR_DATA
UPLOAD_DONE
LIST
hello.txt
END_LIST
DOWNLOAD hello.txt
Hello from Alice!
EOF
QUIT
BYE
Connection closed by foreign host.

🧠 How It Works Internally
Main Components:

    server.c → Core server logic

    client threads → Handle network input/output

    worker threads → Perform upload/download/delete

    SQLite database → Stores users and login history

    mutexes → Prevent conflicts and corruption

Data Flow:

    Client connects → Command parsed

    Task created → Added to task queue

    Worker thread processes task

    Response sent back to correct client

🪪 License

This project is open-source under the MIT License.
You can freely modify and use it for learning, research, or development.

