--
-- PostgreSQL database dump
--

\restrict I4hE8KJdN15NXOtmMnRVjDQcKgNJJ9fDK6k8VpJu9Hx1TnoJdLzb3udhheSlWto

-- Dumped from database version 17.12 (Debian 17.12-1.pgdg13+1)
-- Dumped by pg_dump version 17.12 (Debian 17.12-1.pgdg13+1)

SET statement_timeout = 0;
SET lock_timeout = 0;
SET idle_in_transaction_session_timeout = 0;
SET transaction_timeout = 0;
SET client_encoding = 'UTF8';
SET standard_conforming_strings = on;
SELECT pg_catalog.set_config('search_path', '', false);
SET check_function_bodies = false;
SET xmloption = content;
SET client_min_messages = warning;
SET row_security = off;

SET default_tablespace = '';

SET default_table_access_method = heap;

--
-- Name: t; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.t (
    id integer NOT NULL,
    name character varying(50) NOT NULL,
    score numeric(8,2),
    note text
);


--
-- Data for Name: t; Type: TABLE DATA; Schema: public; Owner: -
--

COPY public.t (id, name, score, note) FROM stdin;
1	张三	95.50	优秀
2	李四	60.00	\N
3	王五	77.25	中等
\.


--
-- Name: t t_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.t
    ADD CONSTRAINT t_pkey PRIMARY KEY (id);


--
-- Name: idx_score; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX idx_score ON public.t USING btree (score);


--
-- PostgreSQL database dump complete
--

\unrestrict I4hE8KJdN15NXOtmMnRVjDQcKgNJJ9fDK6k8VpJu9Hx1TnoJdLzb3udhheSlWto

