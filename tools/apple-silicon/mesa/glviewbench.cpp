/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * glviewbench: a BGLView's frame rate and what a frame costs the processor,
 * at a given view size or the whole screen (GLTeapot's window stops at
 * 1025x1000). A lit, rotating torus (about 6,000 triangles, as GLTeapot
 * draws) is drawn and swapped as fast as it goes (SwapBuffers(false)); each
 * period prints the frames per second and the processor time per frame of
 * this team, of app_server and of the whole system (all cores; idle time
 * subtracted), so that a copy moved from the program into app_server (or
 * out of both) shows.
 *
 *   glviewbench <width>x<height>|full [seconds per period] [periods] [vsync]
 *
 * Sizes are the view's in the desktop's units (half the panel's pixels on
 * the iMac at 200 %); "full" is a borderless window over the whole screen.
 */

#include <Application.h>
#include <DirectWindow.h>
#include <GLView.h>
#include <OS.h>
#include <Roster.h>
#include <Screen.h>
#include <Window.h>

#include <GL/gl.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static int sPeriods = 3;
static double sSeconds = 5;
static bool sVSync = false;


static bigtime_t
team_time(team_id team)
{
	team_usage_info usage;
	if (get_team_usage_info(team, B_TEAM_USAGE_SELF, &usage) != B_OK)
		return 0;
	return usage.user_time + usage.kernel_time;
}


static team_id
app_server_team()
{
	app_info info;
	int32 cookie = 0;
	team_info team;
	while (get_next_team_info(&cookie, &team) == B_OK) {
		if (strstr(team.args, "app_server") != NULL)
			return team.team;
	}
	(void)info;
	return -1;
}


//! The processor time of all cores but their idle time.
static bigtime_t
busy_time(int32* _cpus)
{
	system_info info;
	get_system_info(&info);
	cpu_info cpus[64];
	int32 count = info.cpu_count < 64 ? info.cpu_count : 64;
	get_cpu_info(0, count, cpus);
	bigtime_t active = 0;
	for (int32 i = 0; i < count; i++)
		active += cpus[i].active_time;
	*_cpus = count;
	return active;
}


class BenchView : public BGLView {
public:
	BenchView(BRect frame)
		:
		BGLView(frame, "bench", B_FOLLOW_ALL_SIDES, 0,
			BGL_RGB | BGL_DOUBLE | BGL_DEPTH),
		fThread(-1),
		fQuit(false)
	{
	}

	void AttachedToWindow() override
	{
		BGLView::AttachedToWindow();
		fWidth = Bounds().IntegerWidth() + 1;
		fHeight = Bounds().IntegerHeight() + 1;
		fThread = spawn_thread(_Run, "render", B_DISPLAY_PRIORITY, this);
		resume_thread(fThread);
	}

	void FrameResized(float width, float height) override
	{
		BGLView::FrameResized(width, height);
		fWidth = (int32)width + 1;
		fHeight = (int32)height + 1;
	}

	void DetachedFromWindow() override
	{
		fQuit = true;
		status_t status;
		wait_for_thread(fThread, &status);
		BGLView::DetachedFromWindow();
	}

private:
	static status_t _Run(void* data)
	{
		((BenchView*)data)->_Loop();
		return B_OK;
	}

	void _Mesh()
	{
		const int rings = 64, sides = 48;
		for (int i = 0; i < rings; i++) {
			for (int j = 0; j <= sides; j++) {
				for (int k = 1; k >= 0; k--) {
					float s = (i + k) % rings, t = j % sides;
					float a = s * 2 * M_PI / rings, b = t * 2 * M_PI / sides;
					float nx = cosf(a) * cosf(b), ny = sinf(a) * cosf(b),
						nz = sinf(b);
					fNormals.push(nx, ny, nz);
					fVertices.push((1 + 0.4f * cosf(b)) * cosf(a),
						(1 + 0.4f * cosf(b)) * sinf(a), 0.4f * nz);
				}
			}
		}
		fStrip = (sides + 1) * 2;
		fRings = rings;
	}

	void _Loop()
	{
		_Mesh();
		LockGL();
		glEnable(GL_DEPTH_TEST);
		glEnable(GL_LIGHTING);
		glEnable(GL_LIGHT0);
		glEnable(GL_COLOR_MATERIAL);
		GLfloat light[] = { 1, 1, 2, 0 };
		glLightfv(GL_LIGHT0, GL_POSITION, light);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_NORMAL_ARRAY);
		glVertexPointer(3, GL_FLOAT, 0, fVertices.data);
		glNormalPointer(GL_FLOAT, 0, fNormals.data);
		UnlockGL();

		team_id server = app_server_team();
		int32 cpus;
		bigtime_t start = system_time();
		bigtime_t own = team_time(B_CURRENT_TEAM);
		bigtime_t serverTime = team_time(server);
		bigtime_t busy = busy_time(&cpus);
		uint32 frames = 0;
		int period = -1;	// the first one warms up
		float angle = 0;
		while (!fQuit) {
			LockGL();
			// (the render thread may not ask the view: the window's lock)
			int32 width = fWidth, height = fHeight;
			glViewport(0, 0, width, height);
			glMatrixMode(GL_PROJECTION);
			glLoadIdentity();
			float aspect = (float)width / height;
			glFrustum(-aspect * 0.1, aspect * 0.1, -0.1, 0.1, 0.2, 20);
			glMatrixMode(GL_MODELVIEW);
			glLoadIdentity();
			glTranslatef(0, 0, -4);
			glRotatef(angle, 1, 0.6f, 0.3f);
			glClearColor(0.15f, 0.2f, 0.3f, 1);
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			glColor3f(0.9f, 0.55f, 0.2f);
			for (int i = 0; i < fRings; i++)
				glDrawArrays(GL_TRIANGLE_STRIP, i * fStrip, fStrip);
			SwapBuffers(sVSync);
			UnlockGL();
			angle += 0.5f;
			frames++;

			bigtime_t now = system_time();
			if (now - start >= (bigtime_t)(sSeconds * 1e6)) {
				bigtime_t ownNow = team_time(B_CURRENT_TEAM);
				bigtime_t serverNow = team_time(server);
				bigtime_t busyNow = busy_time(&cpus);
				double elapsed = (now - start) / 1e6;
				if (period >= 0) {
					printf("glviewbench %dx%d: %.1f frames/s; per frame %.3f ms "
						"this team, %.3f ms app_server, %.3f ms all %" B_PRId32
						" cores (%.0f %% of one core busy in all)\n",
						(int)width, (int)height,
						frames / elapsed, (ownNow - own) / 1e3 / frames,
						(serverNow - serverTime) / 1e3 / frames,
						(busyNow - busy) / 1e3 / frames, cpus,
						(busyNow - busy) / 1e4 / elapsed);
					fflush(stdout);
				}
				own = ownNow;
				serverTime = serverNow;
				busy = busyNow;
				start = now;
				frames = 0;
				if (++period >= sPeriods) {
					be_app->PostMessage(B_QUIT_REQUESTED);
					break;
				}
			}
		}
	}

	struct Array {
		float* data = NULL;
		size_t count = 0, size = 0;
		void push(float x, float y, float z)
		{
			if (count + 3 > size) {
				size = size ? size * 2 : 4096;
				data = (float*)realloc(data, size * sizeof(float));
			}
			data[count++] = x;
			data[count++] = y;
			data[count++] = z;
		}
	};

	thread_id fThread;
	volatile bool fQuit;
	volatile int32 fWidth = 1, fHeight = 1;
	Array fVertices, fNormals;
	int fStrip = 0, fRings = 0;
};


// A direct window, as GLTeapot's: libGL presents a BGLView's frames straight
// into the screen only there (BGLView::DirectConnected()).
class BenchWindow : public BDirectWindow {
public:
	BenchWindow(BRect frame, bool full)
		:
		BDirectWindow(frame, "glviewbench",
			full ? B_NO_BORDER_WINDOW_LOOK : B_TITLED_WINDOW_LOOK,
			B_NORMAL_WINDOW_FEEL, B_NOT_ZOOMABLE | B_QUIT_ON_WINDOW_CLOSE)
	{
		fView = new BenchView(Bounds());
		AddChild(fView);
		fView->EnableDirectMode(getenv("GLVIEWBENCH_NO_DIRECT") == NULL);
	}

	~BenchWindow()
	{
		Hide();
		Sync();
	}

	void DirectConnected(direct_buffer_info* info) override
	{
		fView->DirectConnected(info);
		BDirectWindow::DirectConnected(info);
	}

private:
	BenchView* fView;
};


int
main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <width>x<height>|full [seconds] [periods] "
			"[vsync]\n", argv[0]);
		return 1;
	}
	if (argc > 2)
		sSeconds = atof(argv[2]);
	if (argc > 3)
		sPeriods = atoi(argv[3]);
	sVSync = argc > 4 && strcmp(argv[4], "vsync") == 0;
	setvbuf(stdout, NULL, _IOLBF, 0);

	BApplication app("application/x-vnd.airos-glviewbench");
	bool full = strcmp(argv[1], "full") == 0;
	BRect frame;
	if (full)
		frame = BScreen().Frame();
	else {
		int width = 0, height = 0;
		if (sscanf(argv[1], "%dx%d", &width, &height) != 2 || width < 1
			|| height < 1) {
			fprintf(stderr, "bad size %s\n", argv[1]);
			return 1;
		}
		frame.Set(40, 60, 40 + width - 1, 60 + height - 1);
	}
	(new BenchWindow(frame, full))->Show();
	app.Run();
	return 0;
}
