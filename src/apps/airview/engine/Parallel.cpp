/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Parallel.h"

#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <memory>


namespace {


const int kMaxHelpers = 15;


struct Job {
	const std::function<void(int, int)>* function;
	int					count;
	int					step;
	std::atomic<int>	next;
	std::atomic<int>	done;
	pthread_mutex_t		lock;
	pthread_cond_t		finished;

	Job()
		:
		next(0),
		done(0)
	{
		pthread_mutex_init(&lock, NULL);
		pthread_cond_init(&finished, NULL);
	}

	~Job()
	{
		pthread_cond_destroy(&finished);
		pthread_mutex_destroy(&lock);
	}

	// Works until no range is left. The function belongs to the caller,
	// which waits for the ranges that were taken, not for the helpers.
	void Work()
	{
		while (true) {
			int from = next.fetch_add(step);
			if (from >= count)
				return;
			int to = std::min(from + step, count);
			(*function)(from, to);
			if (done.fetch_add(to - from) + to - from == count) {
				pthread_mutex_lock(&lock);
				pthread_cond_broadcast(&finished);
				pthread_mutex_unlock(&lock);
			}
		}
	}
};


pthread_mutex_t sLock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t sWork = PTHREAD_COND_INITIALIZER;
std::deque<std::shared_ptr<Job> >* sJobs;
int sHelpers = -1;


void*
helper_loop(void*)
{
	pthread_mutex_lock(&sLock);
	while (true) {
		while (sJobs->empty())
			pthread_cond_wait(&sWork, &sLock);
		std::shared_ptr<Job> job = sJobs->front();
		if (job->next.load() >= job->count) {
			sJobs->pop_front();
			continue;
		}
		pthread_mutex_unlock(&sLock);
		job->Work();
		pthread_mutex_lock(&sLock);
	}
	return NULL;
}


int
start_helpers()
{
	pthread_mutex_lock(&sLock);
	if (sHelpers < 0) {
		sJobs = new std::deque<std::shared_ptr<Job> >;
			// never deleted: the helpers outlive the static destructors
		int wanted = std::min((int)sysconf(_SC_NPROCESSORS_ONLN) - 1,
			kMaxHelpers);
		sHelpers = 0;
		for (int i = 0; i < wanted; i++) {
			pthread_t thread;
			if (pthread_create(&thread, NULL, &helper_loop, NULL) != 0)
				break;
			pthread_detach(thread);
			sHelpers++;
		}
	}
	int helpers = sHelpers;
	pthread_mutex_unlock(&sLock);
	return helpers;
}


}	// namespace


void
parallel_for(int count, int grain,
	const std::function<void(int from, int to)>& function)
{
	if (count <= 0)
		return;
	grain = std::max(grain, 1);
	int helpers = count > grain ? start_helpers() : 0;
	if (helpers == 0) {
		function(0, count);
		return;
	}

	std::shared_ptr<Job> job(new Job);
	job->function = &function;
	job->count = count;
	// several ranges per thread, as some take longer than others
	job->step = std::max(grain, count / ((helpers + 1) * 4));

	pthread_mutex_lock(&sLock);
	sJobs->push_back(job);
	pthread_cond_broadcast(&sWork);
	pthread_mutex_unlock(&sLock);

	job->Work();

	pthread_mutex_lock(&job->lock);
	while (job->done.load() < count)
		pthread_cond_wait(&job->finished, &job->lock);
	pthread_mutex_unlock(&job->lock);
}
